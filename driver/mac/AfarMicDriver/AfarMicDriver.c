/**
 ******************************************************************************
 * @file    AfarMicDriver.c
 * @author  Afar_C
 * @version 2.0.0
 * @brief   macOS 纯用户态 CoreAudio AudioServerPlugIn 虚拟麦克风驱动（"Afar Virtual Microphone"）。
 *          SPDX-License-Identifier: Apache-2.0
 *          100% 沙盒安全（AudioServerPlugIn_SandboxSafe=true）；零 kext、零 IPC、零 SHM。
 *          同设备双单声道 48kHz Float32 流进程内无锁环回：宿主写 Output 流 -> 录音端读 Input 流。
 ******************************************************************************
 */

#include <CoreAudio/AudioServerPlugIn.h>
#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach_time.h>

#ifndef kAudioDevicePropertyStreamConfiguration
#define kAudioDevicePropertyStreamConfiguration 'slay'
#endif

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#define AFAR_PLUGIN_FACTORY_UUID "8E9B3C41-7A62-4F55-9C2E-1B0D5A8E4F15"
#define AFAR_DEVICE_UID          "com.afar.driver.mic.device"
#define AFAR_DEVICE_MODEL_UID    "com.afar.driver.mic.model"
#define AFAR_DEVICE_NAME         "Afar Virtual Microphone"
#define AFAR_MANUFACTURER        "Afar"

#define AFAR_OBJ_PLUGIN          kAudioObjectPlugInObject
#define AFAR_OBJ_DEVICE          2u
#define AFAR_OBJ_STREAM_IN       3u
#define AFAR_OBJ_STREAM_OUT      4u

#define AFAR_ZTS_PERIOD_FRAMES   4800u /* 100ms clock ring */
#define AFAR_LOOP_CAP            16384u
#define AFAR_LOOP_MASK           (AFAR_LOOP_CAP - 1u)
#define AFAR_SAMPLE_RATE_F64     48000.0
#define AFAR_STALE_US            250000ULL

typedef struct afar_driver_state
{
  AudioServerPlugInDriverInterface *vtbl;
  _Atomic uint32_t ref_count;
  pthread_mutex_t lock;
  AudioServerPlugInHostRef host;
  uint32_t io_clients;
  _Atomic uint64_t anchor_host_time;
  double host_ticks_per_frame;
  _Atomic uint32_t write_idx;
  _Atomic uint32_t read_idx;
  _Atomic uint64_t last_write_us;
  float samples[AFAR_LOOP_CAP];
} afar_driver_state_t;

static AudioServerPlugInDriverInterface g_vtbl;
static afar_driver_state_t g_drv = {
    .vtbl = &g_vtbl,
    .ref_count = 1u,
    .lock = PTHREAD_MUTEX_INITIALIZER,
    .host = NULL,
    .io_clients = 0u,
    .anchor_host_time = 0u,
    .host_ticks_per_frame = 1.0,
    .write_idx = 0u,
    .read_idx = 0u,
    .last_write_us = 0u,
};

static uint64_t afar_now_us(void)
{
  return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000ULL;
}

static bool afar_is_stream_obj(AudioObjectID obj_id)
{
  return (AFAR_OBJ_STREAM_IN == obj_id) || (AFAR_OBJ_STREAM_OUT == obj_id);
}

static void afar_fill_asbd(AudioStreamBasicDescription *asbd)
{
  memset(asbd, 0, sizeof(*asbd));
  asbd->mSampleRate = AFAR_SAMPLE_RATE_F64;
  asbd->mFormatID = kAudioFormatLinearPCM;
  asbd->mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagsNativeEndian |
                       kAudioFormatFlagIsPacked;
  asbd->mBytesPerPacket = 4u;
  asbd->mFramesPerPacket = 1u;
  asbd->mBytesPerFrame = 4u;
  asbd->mChannelsPerFrame = 1u;
  asbd->mBitsPerChannel = 32u;
}

/* ============================ COM / Lifecycle ============================ */

static HRESULT afar_query_interface(void *driver, REFIID uuid, LPVOID *out_iface)
{
  CFUUIDRef req = NULL;
  CFUUIDRef iunk = NULL;
  CFUUIDRef idrv = NULL;
  HRESULT res = E_NOINTERFACE;

  if (NULL == out_iface) { return E_POINTER; }
  *out_iface = NULL;
  req = CFUUIDCreateFromUUIDBytes(NULL, uuid);
  iunk = IUnknownUUID;
  idrv = kAudioServerPlugInDriverInterfaceUUID;
  if ((NULL != req) && (CFEqual(req, iunk) || CFEqual(req, idrv)))
  {
    atomic_fetch_add(&g_drv.ref_count, 1u);
    *out_iface = driver;
    res = S_OK;
  }
  if (NULL != req) { CFRelease(req); }
  return res;
}

static ULONG afar_add_ref(void *driver)
{
  (void)driver;
  return (ULONG)(atomic_fetch_add(&g_drv.ref_count, 1u) + 1u);
}

static ULONG afar_release(void *driver)
{
  uint32_t prev = atomic_fetch_sub(&g_drv.ref_count, 1u);
  (void)driver;
  return (prev > 0u) ? (ULONG)(prev - 1u) : 0u;
}

static OSStatus afar_initialize(AudioServerPlugInDriverRef driver, AudioServerPlugInHostRef host)
{
  mach_timebase_info_data_t tb = {0, 0};

  (void)driver;
  pthread_mutex_lock(&g_drv.lock);
  g_drv.host = host;
  (void)mach_timebase_info(&tb);
  if (0u != tb.numer)
  {
    double ticks_per_sec = (1e9 * (double)tb.denom) / (double)tb.numer;
    g_drv.host_ticks_per_frame = ticks_per_sec / AFAR_SAMPLE_RATE_F64;
  }
  else { g_drv.host_ticks_per_frame = 1.0; }
  pthread_mutex_unlock(&g_drv.lock);
  return kAudioHardwareNoError;
}

static OSStatus afar_create_device(AudioServerPlugInDriverRef d, CFDictionaryRef desc,
                                   const AudioServerPlugInClientInfo *ci, AudioObjectID *out_id)
{ (void)d; (void)desc; (void)ci; (void)out_id; return kAudioHardwareUnsupportedOperationError; }

static OSStatus afar_destroy_device(AudioServerPlugInDriverRef d, AudioObjectID id)
{ (void)d; (void)id; return kAudioHardwareUnsupportedOperationError; }

static OSStatus afar_add_client(AudioServerPlugInDriverRef d, AudioObjectID id,
                                const AudioServerPlugInClientInfo *ci)
{ (void)d; (void)id; (void)ci; return kAudioHardwareNoError; }

static OSStatus afar_remove_client(AudioServerPlugInDriverRef d, AudioObjectID id,
                                   const AudioServerPlugInClientInfo *ci)
{ (void)d; (void)id; (void)ci; return kAudioHardwareNoError; }

static OSStatus afar_perform_cfg(AudioServerPlugInDriverRef d, AudioObjectID id, UInt64 action,
                                 void *info)
{ (void)d; (void)id; (void)action; (void)info; return kAudioHardwareNoError; }

static OSStatus afar_abort_cfg(AudioServerPlugInDriverRef d, AudioObjectID id, UInt64 action,
                               void *info)
{ (void)d; (void)id; (void)action; (void)info; return kAudioHardwareNoError; }

/* ============================ Property Queries ============================ */

static Boolean afar_has_plugin_prop(AudioObjectPropertySelector sel)
{
  switch (sel)
  {
    case kAudioObjectPropertyBaseClass:
    case kAudioObjectPropertyClass:
    case kAudioObjectPropertyOwner:
    case kAudioObjectPropertyManufacturer:
    case kAudioObjectPropertyOwnedObjects:
    case kAudioPlugInPropertyDeviceList:
    case kAudioPlugInPropertyTranslateUIDToDevice:
    case kAudioPlugInPropertyResourceBundle:
      return true;
    default:
      return false;
  }
}

static Boolean afar_has_device_prop(AudioObjectPropertySelector sel)
{
  switch (sel)
  {
    case kAudioObjectPropertyBaseClass:
    case kAudioObjectPropertyClass:
    case kAudioObjectPropertyOwner:
    case kAudioObjectPropertyName:
    case kAudioObjectPropertyManufacturer:
    case kAudioObjectPropertyOwnedObjects:
    case kAudioDevicePropertyDeviceUID:
    case kAudioDevicePropertyModelUID:
    case kAudioDevicePropertyTransportType:
    case kAudioDevicePropertyRelatedDevices:
    case kAudioDevicePropertyClockDomain:
    case kAudioDevicePropertyDeviceIsAlive:
    case kAudioDevicePropertyDeviceIsRunning:
    case kAudioDevicePropertyDeviceCanBeDefaultDevice:
    case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
    case kAudioDevicePropertyLatency:
    case kAudioDevicePropertyStreams:
    case kAudioObjectPropertyControlList:
    case kAudioDevicePropertySafetyOffset:
    case kAudioDevicePropertyNominalSampleRate:
    case kAudioDevicePropertyAvailableNominalSampleRates:
    case kAudioDevicePropertyIsHidden:
    case kAudioDevicePropertyZeroTimeStampPeriod:
    case kAudioDevicePropertyStreamConfiguration:
      return true;
    default:
      return false;
  }
}

static Boolean afar_has_stream_prop(AudioObjectPropertySelector sel)
{
  switch (sel)
  {
    case kAudioObjectPropertyBaseClass:
    case kAudioObjectPropertyClass:
    case kAudioObjectPropertyOwner:
    case kAudioStreamPropertyIsActive:
    case kAudioStreamPropertyDirection:
    case kAudioStreamPropertyTerminalType:
    case kAudioStreamPropertyStartingChannel:
    case kAudioStreamPropertyLatency:
    case kAudioStreamPropertyVirtualFormat:
    case kAudioStreamPropertyPhysicalFormat:
    case kAudioStreamPropertyAvailableVirtualFormats:
    case kAudioStreamPropertyAvailablePhysicalFormats:
      return true;
    default:
      return false;
  }
}

static Boolean afar_has_property(AudioServerPlugInDriverRef driver, AudioObjectID obj_id,
                                 pid_t client_pid, const AudioObjectPropertyAddress *addr)
{
  (void)driver; (void)client_pid;
  if (NULL == addr) { return false; }
  if (AFAR_OBJ_PLUGIN == obj_id) { return afar_has_plugin_prop(addr->mSelector); }
  if (AFAR_OBJ_DEVICE == obj_id) { return afar_has_device_prop(addr->mSelector); }
  if (afar_is_stream_obj(obj_id)) { return afar_has_stream_prop(addr->mSelector); }
  return false;
}

static OSStatus afar_is_prop_settable(AudioServerPlugInDriverRef d, AudioObjectID obj_id,
                                      pid_t pid, const AudioObjectPropertyAddress *addr,
                                      Boolean *out_settable)
{
  (void)d; (void)obj_id; (void)pid; (void)addr;
  if (NULL != out_settable) { *out_settable = false; }
  return kAudioHardwareNoError;
}

static UInt32 afar_device_prop_size(const AudioObjectPropertyAddress *addr)
{
  AudioObjectPropertySelector sel = addr->mSelector;

  if ((kAudioObjectPropertyName == sel) || (kAudioObjectPropertyManufacturer == sel) ||
      (kAudioDevicePropertyDeviceUID == sel) || (kAudioDevicePropertyModelUID == sel))
  {
    return (UInt32)sizeof(CFStringRef);
  }
  if (kAudioDevicePropertyNominalSampleRate == sel) { return (UInt32)sizeof(Float64); }
  if (kAudioDevicePropertyAvailableNominalSampleRates == sel)
  {
    return (UInt32)sizeof(AudioValueRange);
  }
  if (kAudioDevicePropertyStreamConfiguration == sel) { return (UInt32)sizeof(AudioBufferList); }
  if (kAudioObjectPropertyControlList == sel) { return 0u; }
  if ((kAudioObjectPropertyOwnedObjects == sel) || (kAudioDevicePropertyStreams == sel))
  {
    if ((kAudioObjectPropertyScopeInput == addr->mScope) ||
        (kAudioObjectPropertyScopeOutput == addr->mScope))
    {
      return (UInt32)sizeof(AudioObjectID);
    }
    return (UInt32)(2u * sizeof(AudioObjectID));
  }
  return (UInt32)sizeof(UInt32);
}

static OSStatus afar_get_prop_size(AudioServerPlugInDriverRef driver, AudioObjectID obj_id,
                                   pid_t pid, const AudioObjectPropertyAddress *addr,
                                   UInt32 qual_size, const void *qual_data, UInt32 *out_size)
{
  (void)driver; (void)pid; (void)qual_size; (void)qual_data;
  if ((NULL == addr) || (NULL == out_size)) { return kAudioHardwareIllegalOperationError; }
  *out_size = 0u;
  if (AFAR_OBJ_PLUGIN == obj_id)
  {
    *out_size = ((kAudioObjectPropertyManufacturer == addr->mSelector) ||
                 (kAudioPlugInPropertyResourceBundle == addr->mSelector))
                    ? (UInt32)sizeof(CFStringRef)
                    : (UInt32)sizeof(UInt32);
    return kAudioHardwareNoError;
  }
  if (AFAR_OBJ_DEVICE == obj_id)
  {
    *out_size = afar_device_prop_size(addr);
    return kAudioHardwareNoError;
  }
  if (afar_is_stream_obj(obj_id))
  {
    if ((kAudioStreamPropertyVirtualFormat == addr->mSelector) ||
        (kAudioStreamPropertyPhysicalFormat == addr->mSelector))
    {
      *out_size = (UInt32)sizeof(AudioStreamBasicDescription);
    }
    else if ((kAudioStreamPropertyAvailableVirtualFormats == addr->mSelector) ||
             (kAudioStreamPropertyAvailablePhysicalFormats == addr->mSelector))
    {
      *out_size = (UInt32)sizeof(AudioStreamRangedDescription);
    }
    else { *out_size = (UInt32)sizeof(UInt32); }
    return kAudioHardwareNoError;
  }
  return kAudioHardwareBadObjectError;
}

static OSStatus afar_get_plugin_prop(const AudioObjectPropertyAddress *addr, UInt32 qual_size,
                                     const void *qual_data, UInt32 in_size, UInt32 *out_size,
                                     void *out_data)
{
  (void)in_size;
  switch (addr->mSelector)
  {
    case kAudioObjectPropertyBaseClass:
      *((AudioClassID *)out_data) = kAudioObjectClassID; *out_size = sizeof(AudioClassID); break;
    case kAudioObjectPropertyClass:
      *((AudioClassID *)out_data) = kAudioPlugInClassID; *out_size = sizeof(AudioClassID); break;
    case kAudioObjectPropertyOwner:
      *((AudioObjectID *)out_data) = kAudioObjectUnknown; *out_size = sizeof(AudioObjectID); break;
    case kAudioObjectPropertyManufacturer:
      *((CFStringRef *)out_data) = CFSTR(AFAR_MANUFACTURER); *out_size = sizeof(CFStringRef); break;
    case kAudioObjectPropertyOwnedObjects:
    case kAudioPlugInPropertyDeviceList:
      *((AudioObjectID *)out_data) = AFAR_OBJ_DEVICE; *out_size = sizeof(AudioObjectID); break;
    case kAudioPlugInPropertyTranslateUIDToDevice:
    {
      CFStringRef req_uid = ((qual_size == sizeof(CFStringRef)) && (NULL != qual_data))
                                ? *((const CFStringRef *)qual_data)
                                : NULL;
      *((AudioObjectID *)out_data) =
          ((NULL != req_uid) && CFEqual(req_uid, CFSTR(AFAR_DEVICE_UID)))
              ? AFAR_OBJ_DEVICE
              : kAudioObjectUnknown;
      *out_size = sizeof(AudioObjectID);
      break;
    }
    case kAudioPlugInPropertyResourceBundle:
      *((CFStringRef *)out_data) = CFSTR(""); *out_size = sizeof(CFStringRef); break;
    default:
      return kAudioHardwareUnknownPropertyError;
  }
  return kAudioHardwareNoError;
}

static void afar_fill_dev_streams(AudioObjectPropertyScope scope, UInt32 in_size,
                                  UInt32 *out_size, void *out_data)
{
  AudioObjectID *ids = (AudioObjectID *)out_data;

  if (kAudioObjectPropertyScopeInput == scope)
  {
    if (in_size >= sizeof(AudioObjectID))
    {
      ids[0] = AFAR_OBJ_STREAM_IN;
      *out_size = (UInt32)sizeof(AudioObjectID);
    }
    else { *out_size = 0u; }
    return;
  }
  if (kAudioObjectPropertyScopeOutput == scope)
  {
    if (in_size >= sizeof(AudioObjectID))
    {
      ids[0] = AFAR_OBJ_STREAM_OUT;
      *out_size = (UInt32)sizeof(AudioObjectID);
    }
    else { *out_size = 0u; }
    return;
  }
  if (in_size >= (2u * sizeof(AudioObjectID)))
  {
    ids[0] = AFAR_OBJ_STREAM_IN;
    ids[1] = AFAR_OBJ_STREAM_OUT;
    *out_size = (UInt32)(2u * sizeof(AudioObjectID));
  }
  else if (in_size >= sizeof(AudioObjectID))
  {
    ids[0] = AFAR_OBJ_STREAM_IN;
    *out_size = (UInt32)sizeof(AudioObjectID);
  }
  else { *out_size = 0u; }
}

static void afar_fill_stream_cfg(AudioObjectPropertyScope scope, UInt32 in_size,
                                 UInt32 *out_size, void *out_data)
{
  AudioBufferList *abl = (AudioBufferList *)out_data;

  if (in_size < sizeof(AudioBufferList)) { *out_size = 0u; return; }
  if ((kAudioObjectPropertyScopeInput == scope) || (kAudioObjectPropertyScopeOutput == scope))
  {
    abl->mNumberBuffers = 1u;
    abl->mBuffers[0].mNumberChannels = 1u;
    abl->mBuffers[0].mDataByteSize = 0u;
    abl->mBuffers[0].mData = NULL;
  }
  else { abl->mNumberBuffers = 0u; }
  *out_size = (UInt32)sizeof(AudioBufferList);
}

static OSStatus afar_get_device_prop(const AudioObjectPropertyAddress *addr, UInt32 in_size,
                                     UInt32 *out_size, void *out_data)
{
  switch (addr->mSelector)
  {
    case kAudioObjectPropertyBaseClass:
      *((AudioClassID *)out_data) = kAudioObjectClassID; *out_size = sizeof(AudioClassID); break;
    case kAudioObjectPropertyClass:
      *((AudioClassID *)out_data) = kAudioDeviceClassID; *out_size = sizeof(AudioClassID); break;
    case kAudioObjectPropertyOwner:
      *((AudioObjectID *)out_data) = AFAR_OBJ_PLUGIN; *out_size = sizeof(AudioObjectID); break;
    case kAudioObjectPropertyName:
      *((CFStringRef *)out_data) = CFSTR(AFAR_DEVICE_NAME); *out_size = sizeof(CFStringRef); break;
    case kAudioObjectPropertyManufacturer:
      *((CFStringRef *)out_data) = CFSTR(AFAR_MANUFACTURER); *out_size = sizeof(CFStringRef); break;
    case kAudioDevicePropertyDeviceUID:
      *((CFStringRef *)out_data) = CFSTR(AFAR_DEVICE_UID); *out_size = sizeof(CFStringRef); break;
    case kAudioDevicePropertyModelUID:
      *((CFStringRef *)out_data) = CFSTR(AFAR_DEVICE_MODEL_UID); *out_size = sizeof(CFStringRef); break;
    case kAudioDevicePropertyTransportType:
      *((UInt32 *)out_data) = kAudioDeviceTransportTypeVirtual; *out_size = sizeof(UInt32); break;
    case kAudioDevicePropertyRelatedDevices:
      *((AudioObjectID *)out_data) = AFAR_OBJ_DEVICE; *out_size = sizeof(AudioObjectID); break;
    case kAudioDevicePropertyClockDomain:
    case kAudioDevicePropertyLatency:
    case kAudioDevicePropertySafetyOffset:
    case kAudioDevicePropertyIsHidden:
    case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
      *((UInt32 *)out_data) = 0u; *out_size = sizeof(UInt32); break;
    case kAudioDevicePropertyDeviceIsAlive:
      *((UInt32 *)out_data) = 1u; *out_size = sizeof(UInt32); break;
    case kAudioDevicePropertyDeviceCanBeDefaultDevice:
      *((UInt32 *)out_data) = (kAudioObjectPropertyScopeInput == addr->mScope) ? 1u : 0u;
      *out_size = sizeof(UInt32);
      break;
    case kAudioDevicePropertyDeviceIsRunning:
      pthread_mutex_lock(&g_drv.lock);
      *((UInt32 *)out_data) = (g_drv.io_clients > 0u) ? 1u : 0u;
      pthread_mutex_unlock(&g_drv.lock);
      *out_size = sizeof(UInt32);
      break;
    case kAudioObjectPropertyOwnedObjects:
    case kAudioDevicePropertyStreams:
      afar_fill_dev_streams(addr->mScope, in_size, out_size, out_data);
      break;
    case kAudioObjectPropertyControlList:
      *out_size = 0u; break;
    case kAudioDevicePropertyNominalSampleRate:
      *((Float64 *)out_data) = AFAR_SAMPLE_RATE_F64; *out_size = sizeof(Float64); break;
    case kAudioDevicePropertyAvailableNominalSampleRates:
      ((AudioValueRange *)out_data)->mMinimum = AFAR_SAMPLE_RATE_F64;
      ((AudioValueRange *)out_data)->mMaximum = AFAR_SAMPLE_RATE_F64;
      *out_size = sizeof(AudioValueRange);
      break;
    case kAudioDevicePropertyZeroTimeStampPeriod:
      *((UInt32 *)out_data) = AFAR_ZTS_PERIOD_FRAMES; *out_size = sizeof(UInt32); break;
    case kAudioDevicePropertyStreamConfiguration:
      afar_fill_stream_cfg(addr->mScope, in_size, out_size, out_data);
      break;
    default:
      return kAudioHardwareUnknownPropertyError;
  }
  return kAudioHardwareNoError;
}

static OSStatus afar_get_stream_prop(AudioObjectID obj_id, const AudioObjectPropertyAddress *addr,
                                     UInt32 *out_size, void *out_data)
{
  bool is_in = (AFAR_OBJ_STREAM_IN == obj_id);

  switch (addr->mSelector)
  {
    case kAudioObjectPropertyBaseClass:
      *((AudioClassID *)out_data) = kAudioObjectClassID; *out_size = sizeof(AudioClassID); break;
    case kAudioObjectPropertyClass:
      *((AudioClassID *)out_data) = kAudioStreamClassID; *out_size = sizeof(AudioClassID); break;
    case kAudioObjectPropertyOwner:
      *((AudioObjectID *)out_data) = AFAR_OBJ_DEVICE; *out_size = sizeof(AudioObjectID); break;
    case kAudioStreamPropertyIsActive:
    case kAudioStreamPropertyStartingChannel:
      *((UInt32 *)out_data) = 1u; *out_size = sizeof(UInt32); break;
    case kAudioStreamPropertyDirection:
      *((UInt32 *)out_data) = is_in ? 1u : 0u; *out_size = sizeof(UInt32); break;
    case kAudioStreamPropertyTerminalType:
      *((UInt32 *)out_data) = is_in ? kAudioStreamTerminalTypeMicrophone
                                    : kAudioStreamTerminalTypeUnknown;
      *out_size = sizeof(UInt32);
      break;
    case kAudioStreamPropertyLatency:
      *((UInt32 *)out_data) = 0u; *out_size = sizeof(UInt32); break;
    case kAudioStreamPropertyVirtualFormat:
    case kAudioStreamPropertyPhysicalFormat:
      afar_fill_asbd((AudioStreamBasicDescription *)out_data);
      *out_size = sizeof(AudioStreamBasicDescription);
      break;
    case kAudioStreamPropertyAvailableVirtualFormats:
    case kAudioStreamPropertyAvailablePhysicalFormats:
    {
      AudioStreamRangedDescription *rd = (AudioStreamRangedDescription *)out_data;
      afar_fill_asbd(&rd->mFormat);
      rd->mSampleRateRange.mMinimum = AFAR_SAMPLE_RATE_F64;
      rd->mSampleRateRange.mMaximum = AFAR_SAMPLE_RATE_F64;
      *out_size = sizeof(AudioStreamRangedDescription);
      break;
    }
    default:
      return kAudioHardwareUnknownPropertyError;
  }
  return kAudioHardwareNoError;
}

static OSStatus afar_get_prop_data(AudioServerPlugInDriverRef driver, AudioObjectID obj_id,
                                   pid_t pid, const AudioObjectPropertyAddress *addr,
                                   UInt32 qual_size, const void *qual_data, UInt32 in_size,
                                   UInt32 *out_size, void *out_data)
{
  (void)driver; (void)pid;
  if ((NULL == addr) || (NULL == out_size) || (NULL == out_data))
  {
    return kAudioHardwareIllegalOperationError;
  }
  if (AFAR_OBJ_PLUGIN == obj_id)
  {
    return afar_get_plugin_prop(addr, qual_size, qual_data, in_size, out_size, out_data);
  }
  if (AFAR_OBJ_DEVICE == obj_id)
  {
    return afar_get_device_prop(addr, in_size, out_size, out_data);
  }
  if (afar_is_stream_obj(obj_id))
  {
    return afar_get_stream_prop(obj_id, addr, out_size, out_data);
  }
  return kAudioHardwareBadObjectError;
}

static OSStatus afar_set_prop_data(AudioServerPlugInDriverRef d, AudioObjectID id, pid_t pid,
                                   const AudioObjectPropertyAddress *addr, UInt32 qs,
                                   const void *qd, UInt32 ds, const void *data)
{
  (void)d; (void)id; (void)pid; (void)addr; (void)qs; (void)qd; (void)ds; (void)data;
  return kAudioHardwareUnsupportedOperationError;
}

/* ============================ Real-Time In-Process Loopback IO ============================ */

static OSStatus afar_start_io(AudioServerPlugInDriverRef d, AudioObjectID id, UInt32 cid)
{
  (void)d; (void)cid;
  if (AFAR_OBJ_DEVICE != id) { return kAudioHardwareBadObjectError; }
  pthread_mutex_lock(&g_drv.lock);
  if (0u == g_drv.io_clients)
  {
    atomic_store_explicit(&g_drv.anchor_host_time, mach_absolute_time(), memory_order_release);
  }
  g_drv.io_clients++;
  pthread_mutex_unlock(&g_drv.lock);
  return kAudioHardwareNoError;
}

static OSStatus afar_stop_io(AudioServerPlugInDriverRef d, AudioObjectID id, UInt32 cid)
{
  (void)d; (void)cid;
  if (AFAR_OBJ_DEVICE != id) { return kAudioHardwareBadObjectError; }
  pthread_mutex_lock(&g_drv.lock);
  if (g_drv.io_clients > 0u) { g_drv.io_clients--; }
  if (0u == g_drv.io_clients)
  {
    atomic_store_explicit(&g_drv.last_write_us, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_drv.write_idx, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_drv.read_idx, 0u, memory_order_release);
  }
  pthread_mutex_unlock(&g_drv.lock);
  return kAudioHardwareNoError;
}

static OSStatus afar_get_zero_ts(AudioServerPlugInDriverRef d, AudioObjectID id, UInt32 cid,
                                 Float64 *out_sample, UInt64 *out_host, UInt64 *out_seed)
{
  uint64_t now = mach_absolute_time();
  uint64_t anchor = atomic_load_explicit(&g_drv.anchor_host_time, memory_order_acquire);
  double ticks_per_ring = g_drv.host_ticks_per_frame * (double)AFAR_ZTS_PERIOD_FRAMES;
  uint64_t cycles = 0u;

  (void)d; (void)cid;
  if (AFAR_OBJ_DEVICE != id) { return kAudioHardwareBadObjectError; }
  if ((now > anchor) && (ticks_per_ring > 1.0))
  {
    cycles = (uint64_t)((double)(now - anchor) / ticks_per_ring);
  }
  *out_sample = (Float64)(cycles * (uint64_t)AFAR_ZTS_PERIOD_FRAMES);
  *out_host = anchor + (uint64_t)((double)cycles * ticks_per_ring);
  *out_seed = 1u;
  return kAudioHardwareNoError;
}

static OSStatus afar_will_do_io(AudioServerPlugInDriverRef d, AudioObjectID id, UInt32 cid,
                                UInt32 op, Boolean *out_will, Boolean *out_inplace)
{
  (void)d; (void)id; (void)cid;
  if (NULL != out_will)
  {
    *out_will = ((kAudioServerPlugInIOOperationWriteMix == op) ||
                 (kAudioServerPlugInIOOperationReadInput == op))
                    ? true
                    : false;
  }
  if (NULL != out_inplace) { *out_inplace = true; }
  return kAudioHardwareNoError;
}

static OSStatus afar_begin_io(AudioServerPlugInDriverRef d, AudioObjectID id, UInt32 cid,
                              UInt32 op, UInt32 frames, const AudioServerPlugInIOCycleInfo *info)
{ (void)d; (void)id; (void)cid; (void)op; (void)frames; (void)info; return kAudioHardwareNoError; }

static void afar_ring_write(const float *in_f32, uint32_t frames)
{
  uint32_t w = atomic_load_explicit(&g_drv.write_idx, memory_order_relaxed);
  uint32_t i = 0u;

  if (frames > AFAR_LOOP_CAP)
  {
    in_f32 += (frames - AFAR_LOOP_CAP);
    frames = AFAR_LOOP_CAP;
  }
  for (i = 0u; i < frames; i++)
  {
    g_drv.samples[(w + i) & AFAR_LOOP_MASK] = in_f32[i];
  }
  atomic_store_explicit(&g_drv.last_write_us, afar_now_us(), memory_order_relaxed);
  atomic_store_explicit(&g_drv.write_idx, w + frames, memory_order_release);
}

static void afar_ring_read(float *out_f32, uint32_t frames)
{
  uint32_t w = atomic_load_explicit(&g_drv.write_idx, memory_order_acquire);
  uint64_t last = atomic_load_explicit(&g_drv.last_write_us, memory_order_relaxed);
  uint64_t now = afar_now_us();
  uint32_t r = 0u;
  uint32_t avail = 0u;
  uint32_t keep = frames * 2u;
  uint32_t i = 0u;

  if ((0u == last) || ((now > last) && ((now - last) > AFAR_STALE_US)))
  {
    atomic_store_explicit(&g_drv.read_idx, w, memory_order_release);
    memset(out_f32, 0, (size_t)frames * sizeof(float));
    return;
  }
  if (keep > (AFAR_LOOP_CAP / 2u)) { keep = AFAR_LOOP_CAP / 2u; }
  r = atomic_load_explicit(&g_drv.read_idx, memory_order_relaxed);
  avail = w - r;
  if (avail > keep)
  {
    r = w - keep;
    avail = keep;
  }
  for (i = 0u; i < frames; i++)
  {
    out_f32[i] = (i < avail) ? g_drv.samples[(r + i) & AFAR_LOOP_MASK] : 0.0f;
  }
  atomic_store_explicit(&g_drv.read_idx, r + ((frames < avail) ? frames : avail),
                        memory_order_release);
}

static OSStatus afar_do_io(AudioServerPlugInDriverRef d, AudioObjectID id, AudioObjectID stream_id,
                           UInt32 cid, UInt32 op, UInt32 frames,
                           const AudioServerPlugInIOCycleInfo *info, void *main_buf,
                           void *sec_buf)
{
  (void)d; (void)id; (void)stream_id; (void)cid; (void)info; (void)sec_buf;
  if ((NULL == main_buf) || (0u == frames)) { return kAudioHardwareNoError; }
  if (kAudioServerPlugInIOOperationWriteMix == op)
  {
    afar_ring_write((const float *)main_buf, frames);
  }
  else if (kAudioServerPlugInIOOperationReadInput == op)
  {
    afar_ring_read((float *)main_buf, frames);
  }
  return kAudioHardwareNoError;
}

static OSStatus afar_end_io(AudioServerPlugInDriverRef d, AudioObjectID id, UInt32 cid, UInt32 op,
                            UInt32 frames, const AudioServerPlugInIOCycleInfo *info)
{ (void)d; (void)id; (void)cid; (void)op; (void)frames; (void)info; return kAudioHardwareNoError; }

static AudioServerPlugInDriverInterface g_vtbl = {
    NULL,
    afar_query_interface,
    afar_add_ref,
    afar_release,
    afar_initialize,
    afar_create_device,
    afar_destroy_device,
    afar_add_client,
    afar_remove_client,
    afar_perform_cfg,
    afar_abort_cfg,
    afar_has_property,
    afar_is_prop_settable,
    afar_get_prop_size,
    afar_get_prop_data,
    afar_set_prop_data,
    afar_start_io,
    afar_stop_io,
    afar_get_zero_ts,
    afar_will_do_io,
    afar_begin_io,
    afar_do_io,
    afar_end_io,
};

void *AfarMicDriver_Create(CFAllocatorRef allocator, CFUUIDRef type_uuid)
{
  (void)allocator;
  if (CFEqual(type_uuid, kAudioServerPlugInTypeUUID))
  {
    return &g_drv.vtbl;
  }
  return NULL;
}
