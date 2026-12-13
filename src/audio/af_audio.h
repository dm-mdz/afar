/**
 ******************************************************************************
 * @file    af_audio.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   服务层 af_audio（ModID 26）公共契约：UDP AEAD 系统声音 Opus 编码推流与控制状态机。
 ******************************************************************************
 */
#ifndef AF_AUDIO_H
#define AF_AUDIO_H

#include <dm/module.h>
#include <dm/type.h>
#include "../af_events.h"
#include "../plat/af_plat.h"
#include "../plat/af_plat_mic.h"

#ifdef __cplusplus
extern "C"
{
#endif

typedef struct af_audio_start_req
{
  uint8 au8SidBe[8];
  uint8 au8KeyM2I[32]; /* k_aud_m2i */
  uint8 au8KeyI2M[32]; /* k_aud_i2m */
  bool_t bInitDownOn;  /* 初始期望下行开关（默认 DM_FALSE，按需由 HELLO/SET_STATE 拉起采集） */
} af_audio_start_req_st;

typedef struct af_audio_start_res
{
  uint16 u16AudioPort;
  bool_t bDownAvailable; /* 当前宿主是否有可用输出设备（false 时仍绑定端口，不阻断视频） */
  char acErr[32];        /* "" 或 "no_output_device" 等诊断码 */
} af_audio_start_res_st;

/* 测试注入表（NULL 成员回退真实 af_plat_audio_* 实现，供 L1 无声卡/无权限单测） */
typedef struct af_audio_ops
{
  bool_t (*pfIsAvailable)(void);
  int (*pfCapStart)(dm_in const af_plat_aud_cfg_st *pstCfg);
  void (*pfCapStop)(void);
  int (*pfWatchStart)(dm_in af_plat_aud_ev_cb pfOnEv, dm_io void *pvUser);
  void (*pfWatchStop)(void);
  uint32 u32PeerTimeoutMs;  /* 0 = 默认 5000ms */
  uint32 u32DtxKeepaliveMs; /* 0 = 默认 500ms */
} af_audio_ops_st;

typedef struct af_audio_mic_ops
{
  bool_t (*pfIsAvailable)(void);
  int (*pfOpen)(dm_in uint32 u32SampleRate, dm_in uint8 u8Channels);
  int (*pfWrite)(dm_in const int16 *pi16Pcm, dm_in uint32 u32Frames);
  void (*pfClose)(void);
} af_audio_mic_ops_st;

typedef struct af_audio_stats
{
  bool_t bActive;
  bool_t bPeerLocked;
  bool_t bWantDown;
  bool_t bCapRunning;
  bool_t bInDtx;
  bool_t bEncAlive;
  bool_t bKeysZeroed;
  uint8 u8LastStatus;
  uint16 u16AudioPort;
  uint32 u32RxCtlPkts;
  uint32 u32RxReplayDrops;
  uint32 u32RxAuthFails;
  uint32 u32TxDataPkts;
  uint32 u32TxSilencePkts;
  uint32 u32TxKeepalivePkts;
  uint32 u32TxAckPkts;
  uint32 u32TxByePkts;
  uint32 u32PcmDrops;
  uint32 u32LastLossPermille;
  bool_t bWantUp;
  bool_t bUpRunning;
  bool_t bDecAlive;
  uint32 u32RxDataPkts;
  uint32 u32RxPlcFrames;
  uint32 u32RxSilenceFrames;
  uint32 u32RxMicWrites;
  uint32 u32RxJitterDrops;
} af_audio_stats_st;

extern const dm_module_st g_stAfAudioMod;
const dm_module_st *af_audio_module(void);

void af_audio_set_ops(dm_in const af_audio_ops_st *pstOps);
void af_audio_set_mic_ops(dm_in const af_audio_mic_ops_st *pstOps);
bool_t af_audio_is_mic_sink_available(void);
int af_audio_start(dm_in const af_audio_start_req_st *pstReq,
                   dm_out af_audio_start_res_st *pstRes);
void af_audio_force_stop(void);
bool_t af_audio_is_active(void);
void af_audio_get_stats(dm_out af_audio_stats_st *pstOut);

#ifdef __cplusplus
}
#endif

#endif /* AF_AUDIO_H */
