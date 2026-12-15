/**
 ******************************************************************************
 * @file    af_plat_audio_up.m
 * @author  Afar_C
 * @version 2.0.0
 * @brief   AF-015/AF-065a macOS 虚拟麦克风上行写入（CoreAudio Output IOProc 进程内环回）。
 ******************************************************************************
 */

#define DM_LOG_MOD "plat_mic"

#include <dm.h>
#include <dm/log.h>
#include <dm/mem.h>
#include "af_modules.h"
#include "plat/af_plat_mic.h"
#include "plat/af_objc_undef.h"

#import <CoreAudio/CoreAudio.h>
#import <Foundation/Foundation.h>

#include <stdatomic.h>
#include <stddef.h>
#include <string.h>

#define AF_MAC_MIC_DEVICE_UID   "com.afar.driver.mic.device"
#define AF_MAC_MIC_SAMPLE_RATE  48000u
#define AF_MAC_MIC_RING_CAP     16384u
#define AF_MAC_MIC_RING_MASK    (AF_MAC_MIC_RING_CAP - 1u)
#define AF_MAC_MIC_MAX_LAG      11520u
#define AF_MAC_MIC_TRIM_KEEP    3840u

typedef struct af__mac_mic_ctx
{
  bool_t bOpen;
  bool_t bSwitchedDefaultIn;
  bool_t bLoggedActive;
  uint8 u8Channels;
  AudioDeviceID uDevId;
  AudioDeviceID uPrevDefaultIn;
  AudioDeviceIOProcID pIoProcId;
  _Atomic uint32 u32Write;
  _Atomic uint32 u32Read;
  float afRing[AF_MAC_MIC_RING_CAP];
} af__mac_mic_ctx_st;

static af__mac_mic_ctx_st g_stAfMacMic = {
    .uDevId = kAudioObjectUnknown,
    .uPrevDefaultIn = kAudioObjectUnknown,
};

static bool_t af__mac_mic_contains_ci(dm_in const char *pcHay, dm_in const char *pcNeed)
{
  size_t uH = (NULL != pcHay) ? strlen(pcHay) : 0u;
  size_t uN = (NULL != pcNeed) ? strlen(pcNeed) : 0u;
  size_t i = 0u;

  if ((0u == uN) || (uN > uH)) { return DM_FALSE; }
  for (i = 0u; i <= (uH - uN); i++)
  {
    size_t j = 0u;
    bool_t bMatch = DM_TRUE;
    for (j = 0u; j < uN; j++)
    {
      char a = pcHay[i + j];
      char b = pcNeed[j];
      if ((a >= 'A') && (a <= 'Z')) { a = (char)(a + ('a' - 'A')); }
      if ((b >= 'A') && (b <= 'Z')) { b = (char)(b + ('a' - 'A')); }
      if (a != b) { bMatch = DM_FALSE; break; }
    }
    if (bMatch) { return DM_TRUE; }
  }
  return DM_FALSE;
}

bool_t af_plat_mic_name_is_virtual(dm_in const char *pcName)
{
  static const char *const kDeny[] = {"speaker", "headphone", "airpods", "built-in", "hdmi"};
  static const char *const kAllow[] = {"afar virtual mic", "afar mic", "blackhole",
                                       "vb-cable", "virtual audio"};
  size_t i = 0u;

  if ((NULL == pcName) || ('\0' == pcName[0])) { return DM_FALSE; }
  for (i = 0u; i < 5u; i++) { if (af__mac_mic_contains_ci(pcName, kDeny[i])) { return DM_FALSE; } }
  for (i = 0u; i < 5u; i++) { if (af__mac_mic_contains_ci(pcName, kAllow[i])) { return DM_TRUE; } }
  return DM_FALSE;
}

typedef bool_t (*af__mac_dev_match_fn)(dm_in AudioDeviceID uDevId);

static bool_t af__mac_dev_has_channels(dm_in AudioDeviceID uDevId,
                                       dm_in AudioObjectPropertyScope uScope)
{
  AudioObjectPropertyAddress stCfg = {kAudioDevicePropertyStreamConfiguration, uScope,
                                      kAudioObjectPropertyElementMain};
  UInt32 u32Sz = 0u;
  AudioBufferList *pstAbl = NULL;
  bool_t bHas = DM_FALSE;
  UInt32 i = 0u;

  if ((noErr != AudioObjectGetPropertyDataSize(uDevId, &stCfg, 0u, NULL, &u32Sz)) ||
      (u32Sz < sizeof(AudioBufferList)))
  {
    return DM_FALSE;
  }
  pstAbl = (AudioBufferList *)dm_malloc_tag((size_t)u32Sz, AF_TAG_AUDIO);
  if (NULL == pstAbl) { return DM_FALSE; }
  if (noErr == AudioObjectGetPropertyData(uDevId, &stCfg, 0u, NULL, &u32Sz, pstAbl))
  {
    for (i = 0u; i < pstAbl->mNumberBuffers; i++)
    {
      if (pstAbl->mBuffers[i].mNumberChannels > 0u) { bHas = DM_TRUE; break; }
    }
  }
  dm_free_tag(pstAbl);
  return bHas;
}

static bool_t af__mac_dev_get_str(dm_in AudioDeviceID uDevId,
                                  dm_in AudioObjectPropertySelector uSel,
                                  dm_out char *pcBuf, dm_in size_t uCap)
{
  AudioObjectPropertyAddress stAddr = {uSel, kAudioObjectPropertyScopeGlobal,
                                       kAudioObjectPropertyElementMain};
  CFStringRef pStr = NULL;
  UInt32 uSz = (UInt32)sizeof(pStr);
  bool_t bOk = DM_FALSE;

  if ((NULL == pcBuf) || (0u == uCap)) { return DM_FALSE; }
  if ((noErr != AudioObjectGetPropertyData(uDevId, &stAddr, 0u, NULL, &uSz, &pStr)) ||
      (NULL == pStr))
  {
    return DM_FALSE;
  }
  bOk = CFStringGetCString(pStr, pcBuf, (CFIndex)uCap, kCFStringEncodingUTF8) ? DM_TRUE : DM_FALSE;
  CFRelease(pStr);
  return bOk;
}

static bool_t af__mac_dev_is_afar_loopback(dm_in AudioDeviceID uDevId)
{
  char acUid[128];

  if (!af__mac_dev_get_str(uDevId, kAudioDevicePropertyDeviceUID, acUid, sizeof(acUid)))
  {
    return DM_FALSE;
  }
  if (0 != strcmp(acUid, AF_MAC_MIC_DEVICE_UID)) { return DM_FALSE; }
  return af__mac_dev_has_channels(uDevId, kAudioObjectPropertyScopeOutput);
}

static bool_t af__mac_dev_is_blackhole_out(dm_in AudioDeviceID uDevId)
{
  char acName[128];

  if (!af__mac_dev_has_channels(uDevId, kAudioObjectPropertyScopeOutput)) { return DM_FALSE; }
  if (!af__mac_dev_get_str(uDevId, kAudioObjectPropertyName, acName, sizeof(acName)))
  {
    return DM_FALSE;
  }
  return af__mac_mic_contains_ci(acName, "blackhole");
}

static bool_t af__mac_find_device(dm_in af__mac_dev_match_fn pfMatch,
                                  dm_out AudioDeviceID *puOutDev)
{
  AudioObjectPropertyAddress stAddr = {kAudioHardwarePropertyDevices,
                                       kAudioObjectPropertyScopeGlobal,
                                       kAudioObjectPropertyElementMain};
  UInt32 u32Sz = 0u;
  AudioDeviceID *puDevs = NULL;
  UInt32 i = 0u;
  bool_t bFound = DM_FALSE;

  if (NULL != puOutDev) { *puOutDev = kAudioObjectUnknown; }
  if ((NULL == pfMatch) ||
      (noErr != AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &stAddr, 0u, NULL,
                                               &u32Sz)) ||
      (u32Sz < sizeof(AudioDeviceID)))
  {
    return DM_FALSE;
  }
  puDevs = (AudioDeviceID *)dm_malloc_tag((size_t)u32Sz, AF_TAG_AUDIO);
  if (NULL == puDevs) { return DM_FALSE; }
  if (noErr == AudioObjectGetPropertyData(kAudioObjectSystemObject, &stAddr, 0u, NULL, &u32Sz,
                                          puDevs))
  {
    for (i = 0u; i < (u32Sz / (UInt32)sizeof(AudioDeviceID)); i++)
    {
      if (pfMatch(puDevs[i]))
      {
        if (NULL != puOutDev) { *puOutDev = puDevs[i]; }
        bFound = DM_TRUE;
        break;
      }
    }
  }
  dm_free_tag(puDevs);
  return bFound;
}

static bool_t af__mac_get_default_input(dm_out AudioDeviceID *puOutDev)
{
  AudioObjectPropertyAddress stAddr = {kAudioHardwarePropertyDefaultInputDevice,
                                       kAudioObjectPropertyScopeGlobal,
                                       kAudioObjectPropertyElementMain};
  AudioDeviceID uDev = kAudioObjectUnknown;
  UInt32 u32Sz = (UInt32)sizeof(uDev);

  if (NULL == puOutDev) { return DM_FALSE; }
  *puOutDev = kAudioObjectUnknown;
  if ((noErr != AudioObjectGetPropertyData(kAudioObjectSystemObject, &stAddr, 0u, NULL, &u32Sz,
                                           &uDev)) ||
      (kAudioObjectUnknown == uDev))
  {
    return DM_FALSE;
  }
  *puOutDev = uDev;
  return DM_TRUE;
}

static bool_t af__mac_set_default_input(dm_in AudioDeviceID uDevId)
{
  AudioObjectPropertyAddress stAddr = {kAudioHardwarePropertyDefaultInputDevice,
                                       kAudioObjectPropertyScopeGlobal,
                                       kAudioObjectPropertyElementMain};
  AudioDeviceID uVal = uDevId;

  if (kAudioObjectUnknown == uVal) { return DM_FALSE; }
  return (noErr == AudioObjectSetPropertyData(kAudioObjectSystemObject, &stAddr, 0u, NULL,
                                              (UInt32)sizeof(uVal), &uVal))
             ? DM_TRUE
             : DM_FALSE;
}

static bool_t af__mac_dev_is_alive(dm_in AudioDeviceID uDevId)
{
  AudioObjectPropertyAddress stAddr = {kAudioDevicePropertyDeviceIsAlive,
                                       kAudioObjectPropertyScopeGlobal,
                                       kAudioObjectPropertyElementMain};
  UInt32 u32Alive = 0u;
  UInt32 u32Sz = (UInt32)sizeof(u32Alive);

  if (kAudioObjectUnknown == uDevId) { return DM_FALSE; }
  if (noErr != AudioObjectGetPropertyData(uDevId, &stAddr, 0u, NULL, &u32Sz, &u32Alive))
  {
    return DM_FALSE;
  }
  return (0u != u32Alive) ? DM_TRUE : DM_FALSE;
}

static void af__mac_try_switch_default_in(dm_in AudioDeviceID uAfarDev)
{
  AudioDeviceID uCurIn = kAudioObjectUnknown;

  g_stAfMacMic.bSwitchedDefaultIn = DM_FALSE;
  g_stAfMacMic.uPrevDefaultIn = kAudioObjectUnknown;
  if (!af__mac_dev_has_channels(uAfarDev, kAudioObjectPropertyScopeInput))
  {
    DM_LOG_WARN("Afar Virtual Microphone has no input stream; keeping current default input");
    return;
  }
  if (!af__mac_get_default_input(&uCurIn)) { uCurIn = kAudioObjectUnknown; }
  if (uCurIn == uAfarDev)
  {
    DM_LOG_INFO("macOS default input already Afar Virtual Microphone (%u)", (unsigned)uAfarDev);
    return;
  }
  if (af__mac_set_default_input(uAfarDev))
  {
    g_stAfMacMic.bSwitchedDefaultIn = DM_TRUE;
    g_stAfMacMic.uPrevDefaultIn = uCurIn;
    DM_LOG_INFO("switched macOS default input %u -> Afar Virtual Microphone (%u)",
                (unsigned)uCurIn, (unsigned)uAfarDev);
    return;
  }
  DM_LOG_WARN("failed to switch macOS default input %u -> Afar Virtual Microphone (%u)",
              (unsigned)uCurIn, (unsigned)uAfarDev);
}

static void af__mac_restore_default_in(void)
{
  AudioDeviceID uPrev = g_stAfMacMic.uPrevDefaultIn;
  AudioDeviceID uAfar = g_stAfMacMic.uDevId;
  AudioDeviceID uCur = kAudioObjectUnknown;

  if (!g_stAfMacMic.bSwitchedDefaultIn) { return; }
  g_stAfMacMic.bSwitchedDefaultIn = DM_FALSE;
  g_stAfMacMic.uPrevDefaultIn = kAudioObjectUnknown;
  if (af__mac_get_default_input(&uCur) && (kAudioObjectUnknown != uAfar) && (uCur != uAfar))
  {
    DM_LOG_INFO("user switched macOS default input -> %u during stream; keeping user choice",
                (unsigned)uCur);
    return;
  }
  if ((kAudioObjectUnknown == uPrev) || (!af__mac_dev_is_alive(uPrev)))
  {
    DM_LOG_WARN("previous macOS default input (%u) not alive; skipping restore", (unsigned)uPrev);
    return;
  }
  if (af__mac_set_default_input(uPrev))
  {
    DM_LOG_INFO("restored macOS default input -> %u", (unsigned)uPrev);
    return;
  }
  DM_LOG_WARN("failed to restore macOS default input -> %u", (unsigned)uPrev);
}

static void af__mac_disable_input_usage(dm_in AudioDeviceID uDevId,
                                        dm_in AudioDeviceIOProcID pProcId)
{
  AudioObjectPropertyAddress stAddr = {kAudioDevicePropertyIOProcStreamUsage,
                                       kAudioObjectPropertyScopeInput,
                                       kAudioObjectPropertyElementMain};
  UInt32 u32Sz = 0u;
  AudioHardwareIOProcStreamUsage *pstUse = NULL;
  UInt32 i = 0u;

  if ((noErr != AudioObjectGetPropertyDataSize(uDevId, &stAddr, 0u, NULL, &u32Sz)) ||
      (u32Sz < offsetof(AudioHardwareIOProcStreamUsage, mStreamIsOn)))
  {
    return;
  }
  pstUse = (AudioHardwareIOProcStreamUsage *)dm_malloc_tag((size_t)u32Sz, AF_TAG_AUDIO);
  if (NULL == pstUse) { return; }
  memset(pstUse, 0, (size_t)u32Sz);
  pstUse->mIOProc = (void *)pProcId;
  if ((noErr == AudioObjectGetPropertyData(uDevId, &stAddr, 0u, NULL, &u32Sz, pstUse)) &&
      (u32Sz >= offsetof(AudioHardwareIOProcStreamUsage, mStreamIsOn)))
  {
    UInt32 u32MaxS = (u32Sz - (UInt32)offsetof(AudioHardwareIOProcStreamUsage, mStreamIsOn)) /
                     (UInt32)sizeof(UInt32);
    UInt32 u32Cnt = (pstUse->mNumberStreams < u32MaxS) ? pstUse->mNumberStreams : u32MaxS;
    for (i = 0u; i < u32Cnt; i++) { pstUse->mStreamIsOn[i] = 0u; }
    (void)AudioObjectSetPropertyData(uDevId, &stAddr, 0u, NULL, u32Sz, pstUse);
  }
  dm_free_tag(pstUse);
}

static void af__mac_zero_out_abl(dm_io AudioBufferList *pOutData)
{
  UInt32 b = 0u;

  for (b = 0u; b < pOutData->mNumberBuffers; b++)
  {
    if ((NULL != pOutData->mBuffers[b].mData) && (pOutData->mBuffers[b].mDataByteSize > 0u))
    {
      memset(pOutData->mBuffers[b].mData, 0, (size_t)pOutData->mBuffers[b].mDataByteSize);
    }
  }
}

static void af__mac_fill_out_buf(dm_io AudioBuffer *pBuf, dm_in uint32 u32R,
                                 dm_in uint32 u32Avail, dm_in uint32 u32Frames)
{
  float *pfOut = (float *)pBuf->mData;
  uint32 u32Ch = (uint32)pBuf->mNumberChannels;
  uint32 u32CapF = 0u;
  uint32 u32N = 0u;
  uint32 i = 0u;
  uint32 c = 0u;

  if ((NULL == pfOut) || (0u == u32Ch)) { return; }
  u32CapF = (uint32)(pBuf->mDataByteSize / (u32Ch * (UInt32)sizeof(float)));
  u32N = (u32Frames < u32CapF) ? u32Frames : u32CapF;
  if (1u == u32Ch)
  {
    for (i = 0u; i < u32N; i++)
    {
      pfOut[i] = (i < u32Avail) ? g_stAfMacMic.afRing[(u32R + i) & AF_MAC_MIC_RING_MASK] : 0.0f;
    }
    return;
  }
  for (i = 0u; i < u32N; i++)
  {
    float fSmp = (i < u32Avail) ? g_stAfMacMic.afRing[(u32R + i) & AF_MAC_MIC_RING_MASK] : 0.0f;
    for (c = 0u; c < u32Ch; c++) { pfOut[(i * u32Ch) + c] = fSmp; }
  }
}

static OSStatus af__mac_io_proc(AudioObjectID uDev, const AudioTimeStamp *pNow,
                                const AudioBufferList *pInData, const AudioTimeStamp *pInTime,
                                AudioBufferList *pOutData, const AudioTimeStamp *pOutTime,
                                void *pvClientData)
{
  uint32 u32R = 0u;
  uint32 u32W = 0u;
  uint32 u32Avail = 0u;
  uint32 u32Frames = 0u;
  uint32 u32Ch0 = 0u;
  UInt32 b = 0u;

  (void)uDev; (void)pNow; (void)pInData; (void)pInTime; (void)pOutTime; (void)pvClientData;
  if ((NULL == pOutData) || (0u == pOutData->mNumberBuffers)) { return noErr; }
  u32Ch0 = (uint32)pOutData->mBuffers[0].mNumberChannels;
  if ((NULL == pOutData->mBuffers[0].mData) || (0u == u32Ch0)) { return noErr; }
  u32Frames = (uint32)(pOutData->mBuffers[0].mDataByteSize / (u32Ch0 * (UInt32)sizeof(float)));
  if (0u == u32Frames) { return noErr; }
  u32R = atomic_load_explicit(&g_stAfMacMic.u32Read, memory_order_relaxed);
  u32W = atomic_load_explicit(&g_stAfMacMic.u32Write, memory_order_acquire);
  u32Avail = u32W - u32R;
  if (0u == u32Avail)
  {
    af__mac_zero_out_abl(pOutData);
    return noErr;
  }
  if (u32Avail > AF_MAC_MIC_MAX_LAG)
  {
    u32R = u32W - AF_MAC_MIC_TRIM_KEEP;
    u32Avail = AF_MAC_MIC_TRIM_KEEP;
  }
  for (b = 0u; b < pOutData->mNumberBuffers; b++)
  {
    af__mac_fill_out_buf(&pOutData->mBuffers[b], u32R, u32Avail, u32Frames);
  }
  atomic_store_explicit(&g_stAfMacMic.u32Read, u32R + ((u32Frames < u32Avail) ? u32Frames : u32Avail),
                        memory_order_release);
  return noErr;
}

static int af__mac_start_loopback(dm_in AudioDeviceID uDevId)
{
  AudioDeviceIOProcID pProcId = NULL;
  OSStatus iOs = noErr;

  atomic_store_explicit(&g_stAfMacMic.u32Write, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_stAfMacMic.u32Read, 0u, memory_order_relaxed);
  g_stAfMacMic.bLoggedActive = DM_FALSE;
  iOs = AudioDeviceCreateIOProcID(uDevId, af__mac_io_proc, NULL, &pProcId);
  if ((noErr != iOs) || (NULL == pProcId))
  {
    DM_LOG_WARN("AudioDeviceCreateIOProcID(dev=%u) failed: %d", (unsigned)uDevId, (int)iOs);
    return DM_FAILD;
  }
  af__mac_disable_input_usage(uDevId, pProcId);
  iOs = AudioDeviceStart(uDevId, pProcId);
  if (noErr != iOs)
  {
    DM_LOG_WARN("AudioDeviceStart(dev=%u) failed: %d", (unsigned)uDevId, (int)iOs);
    (void)AudioDeviceDestroyIOProcID(uDevId, pProcId);
    return DM_FAILD;
  }
  g_stAfMacMic.uDevId = uDevId;
  g_stAfMacMic.pIoProcId = pProcId;
  return DM_SUCCESS;
}

bool_t af_plat_mic_available(void)
{
  if (af__mac_find_device(af__mac_dev_is_afar_loopback, NULL)) { return DM_TRUE; }
  return af__mac_find_device(af__mac_dev_is_blackhole_out, NULL);
}

int af_plat_mic_open(dm_in uint32 u32SampleRate, dm_in uint8 u8Channels)
{
  AudioDeviceID uDevId = kAudioObjectUnknown;
  bool_t bIsAfar = DM_FALSE;
  int iRc = AF_ERR_AUDIO_NO_DEV;

  if ((AF_MAC_MIC_SAMPLE_RATE != u32SampleRate) || ((1u != u8Channels) && (2u != u8Channels)))
  {
    return DM_INVALID;
  }
  if (g_stAfMacMic.bOpen) { return AF_ERR_AUDIO_BUSY; }
  if (af__mac_find_device(af__mac_dev_is_afar_loopback, &uDevId)) { bIsAfar = DM_TRUE; }
  else if (!af__mac_find_device(af__mac_dev_is_blackhole_out, &uDevId))
  {
    return AF_ERR_AUDIO_NO_DEV;
  }
  iRc = af__mac_start_loopback(uDevId);
  if (DM_SUCCESS != iRc) { return iRc; }
  if (bIsAfar) { af__mac_try_switch_default_in(uDevId); }
  g_stAfMacMic.u8Channels = u8Channels;
  g_stAfMacMic.bOpen = DM_TRUE;
  DM_LOG_INFO("macOS virtual mic CoreAudio loopback opened (dev=%u ch=%u afar=%u)",
              (unsigned)uDevId, (unsigned)u8Channels, bIsAfar ? 1u : 0u);
  return DM_SUCCESS;
}

int af_plat_mic_write(dm_in const int16 *pi16Pcm, dm_in uint32 u32Frames)
{
  uint32 u32W = 0u;
  uint32 u32R = 0u;
  uint32 i = 0u;
  bool_t bHasAudio = DM_FALSE;

  if ((NULL == pi16Pcm) || (0u == u32Frames)) { return DM_INVALID; }
  if (!g_stAfMacMic.bOpen) { return AF_ERR_AUDIO_NO_DEV; }
  u32W = atomic_load_explicit(&g_stAfMacMic.u32Write, memory_order_relaxed);
  u32R = atomic_load_explicit(&g_stAfMacMic.u32Read, memory_order_acquire);
  if (((u32W - u32R) + u32Frames) > AF_MAC_MIC_RING_CAP) { return DM_SUCCESS; }
  for (i = 0u; i < u32Frames; i++)
  {
    float fSmp = 0.0f;
    if (2u == g_stAfMacMic.u8Channels)
    {
      int32 i32L = (int32)pi16Pcm[i * 2u];
      int32 i32R = (int32)pi16Pcm[(i * 2u) + 1u];
      if ((0 != i32L) || (0 != i32R)) { bHasAudio = DM_TRUE; }
      fSmp = (float)(i32L + i32R) / 65536.0f;
    }
    else
    {
      int16 i16S = pi16Pcm[i];
      if (0 != i16S) { bHasAudio = DM_TRUE; }
      fSmp = (float)i16S / 32768.0f;
    }
    g_stAfMacMic.afRing[(u32W + i) & AF_MAC_MIC_RING_MASK] = fSmp;
  }
  atomic_store_explicit(&g_stAfMacMic.u32Write, u32W + u32Frames, memory_order_release);
  if (bHasAudio && (!g_stAfMacMic.bLoggedActive))
  {
    g_stAfMacMic.bLoggedActive = DM_TRUE;
    DM_LOG_INFO("macOS virtual mic loopback active (dev=%u)", (unsigned)g_stAfMacMic.uDevId);
  }
  return DM_SUCCESS;
}

void af_plat_mic_close(void)
{
  if ((kAudioObjectUnknown != g_stAfMacMic.uDevId) && (NULL != g_stAfMacMic.pIoProcId))
  {
    (void)AudioDeviceStop(g_stAfMacMic.uDevId, g_stAfMacMic.pIoProcId);
    (void)AudioDeviceDestroyIOProcID(g_stAfMacMic.uDevId, g_stAfMacMic.pIoProcId);
  }
  g_stAfMacMic.pIoProcId = NULL;
  g_stAfMacMic.uDevId = kAudioObjectUnknown;
  af__mac_restore_default_in();
  g_stAfMacMic.bOpen = DM_FALSE;
  g_stAfMacMic.bLoggedActive = DM_FALSE;
}
