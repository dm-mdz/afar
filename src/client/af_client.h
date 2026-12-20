/**
 * @file    af_client.h
 * @brief   Afar 桌面控端共享纯 C11 核心静态库唯一公共契约（Apache-2.0，零 OS 头，零 <uv.h>）。
 *          SPDX-License-Identifier: Apache-2.0
 */
#ifndef AF_CLIENT_H
#define AF_CLIENT_H

#include "af_direct_proto.h"
#include "af_modules.h"
#include "base/af_rt.h"
#include <dm/diag.h>
#include <dm/type.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- 1. 控端专属错误码（AF_MOD_CLIENT = 27u；按 af_rt.h:22-23 展开为 -211001..-211021） ---- */
#define AF_ERR_CLI_BAD_ARG         AF_MOD_ERR(AF_MOD_CLIENT, 1)
#define AF_ERR_CLI_NOT_FOUND       AF_MOD_ERR(AF_MOD_CLIENT, 2)
#define AF_ERR_CLI_SELF_LOOP       AF_MOD_ERR(AF_MOD_CLIENT, 3)
#define AF_ERR_CLI_MITM            AF_MOD_ERR(AF_MOD_CLIENT, 4)
#define AF_ERR_CLI_OFFLINE         AF_MOD_ERR(AF_MOD_CLIENT, 5)
#define AF_ERR_CLI_UNAUTH          AF_MOD_ERR(AF_MOD_CLIENT, 6)
#define AF_ERR_CLI_WRONG_CODE      AF_MOD_ERR(AF_MOD_CLIENT, 7)
#define AF_ERR_CLI_PAIR_CLOSED     AF_MOD_ERR(AF_MOD_CLIENT, 8)
#define AF_ERR_CLI_LOCKED          AF_MOD_ERR(AF_MOD_CLIENT, 9)
#define AF_ERR_CLI_PERM_MISSING    AF_MOD_ERR(AF_MOD_CLIENT, 10)
#define AF_ERR_CLI_STREAM_BUSY     AF_MOD_ERR(AF_MOD_CLIENT, 11)
#define AF_ERR_CLI_STREAM_STOPPING AF_MOD_ERR(AF_MOD_CLIENT, 12)
#define AF_ERR_CLI_MAC_LOCKED_ONLY AF_MOD_ERR(AF_MOD_CLIENT, 13)
#define AF_ERR_CLI_KEYRING_UNAVAIL AF_MOD_ERR(AF_MOD_CLIENT, 14)
#define AF_ERR_CLI_UNSUPPORTED     AF_MOD_ERR(AF_MOD_CLIENT, 15)
#define AF_ERR_CLI_CLIP_TOO_BIG    AF_MOD_ERR(AF_MOD_CLIENT, 16)
#define AF_ERR_CLI_CLIP_UNSUP      AF_MOD_ERR(AF_MOD_CLIENT, 17)
#define AF_ERR_CLI_CODEC_420       AF_MOD_ERR(AF_MOD_CLIENT, 18)
#define AF_ERR_CLI_AEAD_FAIL       AF_MOD_ERR(AF_MOD_CLIENT, 19)
#define AF_ERR_CLI_TIMEOUT         AF_MOD_ERR(AF_MOD_CLIENT, 20)
#define AF_ERR_CLI_STATE           AF_MOD_ERR(AF_MOD_CLIENT, 21)

#define AF_CLI_MAX_DEVS            32u
#define AF_CLI_MAX_ADDRS           8u
#define AF_CLI_FP_HEX_LEN          64u
#define AF_CLI_DIAG_RING_MAX       20u
#define AF_CLI_CLIP_TEXT_MAX       (64u * 1024u)
#define AF_CLI_CLIP_PNG_MAX        (10u * 1024u * 1024u)

/* ---- 2. 会话单真源状态与退出原因枚举（对齐 app.js:2087-2120） ---- */
typedef enum af_cli_state
{
  AF_CLI_ST_IDLE = 0,
  AF_CLI_ST_CONNECTING = 1,
  AF_CLI_ST_STREAMING = 2,
  AF_CLI_ST_HUD_OPEN = 3,
  AF_CLI_ST_RECONNECTING = 4,
  AF_CLI_ST_STOPPING = 5
} af_cli_state_et;

typedef enum af_cli_end_reason
{
  AF_CLI_END_USER = 0,        /* 用户主动退出 */
  AF_CLI_END_PRODRAW = 1,     /* 保留与 iPad 对齐，桌面端不触发 */
  AF_CLI_END_SWITCH_DEV = 2,  /* 切换至另一台设备 */
  AF_CLI_END_NET_LOST = 3,    /* 心跳超时/重连耗尽 */
  AF_CLI_END_SEC_FAIL = 4,    /* AEAD 或指纹校验失败 */
  AF_CLI_END_ERROR = 5,       /* 远端断链或硬件解码不可恢复错误 */
  AF_CLI_END_FALLBACK_420 = 6 /* 硬件解码不支持 4:4:4，自动降级 4:2:0 重协商 */
} af_cli_end_reason_et;

typedef enum af_cli_trace_mod
{
  AF_CLI_TRACE_OFF = 0,
  AF_CLI_TRACE_VID = 1,
  AF_CLI_TRACE_IN = 2,
  AF_CLI_TRACE_AUD = 3,
  AF_CLI_TRACE_HUD = 4,
  AF_CLI_TRACE_ALL = 5
} af_cli_trace_mod_et;

/* ---- 3. 平台能力、发现条目、媒体帧与输入事件结构 ---- */
typedef struct af_cli_caps
{
  char acPlatform[16];     /* "windows" | "macos" | "linux" */
  bool_t bIsDesktop;       /* 固定 DM_TRUE */
  bool_t bSidecar;         /* 固定 DM_FALSE */
  bool_t bBtKbd;           /* 固定 DM_FALSE */
  bool_t bHasBattery;      /* 硬件探针只读：台式机 DM_FALSE，笔记本 DM_TRUE */
  int32 i32BatteryPct;     /* 0..100，无电池为 -1 */
  bool_t bBatteryCharging;
  bool_t bCodec444;        /* 本机硬解支持 HEVC 4:4:4 */
  char acEscapeHotkey[32]; /* "Ctrl+Alt+Shift+Q" */
  char acSelfFp[65];       /* 本机 afar-agent 证书 SHA-256 64 位小写 hex（防自环） */
  uint16 u16MaxFps;        /* G8: probed display Hz mapped to 60 or 120 (0 -> default 60) */
} af_cli_caps_st;

typedef struct af_cli_mdns_item
{
  char acName[65];
  char acHost[65];
  char acHostOs[16];
  char aacAddrs[AF_CLI_MAX_ADDRS][64];
  uint32 u32AddrCnt;
  uint16 u16Port;
  char acFpHint[65]; /* 可选 TXT 记录指纹提示；最终以 TLS 握手实测指纹为准 */
} af_cli_mdns_item_st;

typedef struct af_cli_vid_frame
{
  uint64 u64Gen;
  uint32 u32FrameSeq;
  uint32 u32Flags;      /* AF_VFLAG_* */
  uint64 u64CaptureUs;
  const uint8 *pu8Data; /* CONFIG 载荷或 HVCC 4 字节长度前缀 HEVC NALU */
  uint32 u32Len;
  uint16 u16Width;
  uint16 u16Height;
} af_cli_vid_frame_st;

typedef struct af_cli_aud_pcm
{
  const int16 *pi16Samples; /* 48kHz S16LE interleaved */
  uint32 u32Frames;         /* 960 (20ms) */
  uint8 u8Channels;         /* 2(下行) 或 1(上行) */
  bool_t bDiscontinuity;
} af_cli_aud_pcm_st;

typedef struct af_cli_in_ev
{
  uint8 u8Kind;  /* AF_EV_MOUSE_ABS | AF_EV_MOUSE_BTN | AF_EV_KEY | AF_EV_TEXT_COMMIT 等 */
  uint8 u8Flags; /* AF_IN_FLAG_RELEASE_ALL 等 */
  uint16 u16HidUsage;
  uint8 u8Btn;
  bool_t bDown;
  float fNx; /* [0.0f, 1.0f] */
  float fNy; /* [0.0f, 1.0f] */
  int32 i32RelDx;
  int32 i32RelDy;
  int32 i32WheelX;
  int32 i32WheelY;
  const uint8 *pu8Utf8; /* 仅 AF_EV_TEXT_COMMIT */
  uint32 u32Utf8Len;
} af_cli_in_ev_st;

typedef struct af_cli_hit_rect
{
  int32 i32X;
  int32 i32Y;
  int32 i32W;
  int32 i32H;
} af_cli_hit_rect_st;

typedef struct af_cli_diag_trans
{
  uint64 u64TsMs;
  uint64 u64Gen;
  af_cli_state_et ePrev;
  af_cli_state_et eCur;
  char acReason[32];
} af_cli_diag_trans_st;

typedef struct af_cli_diag_snap
{
  af_cli_state_et eState;
  uint64 u64Gen;
  char acTargetName[65]; /* 脱敏设备展示名，绝不含凭据 */
  char acHudMode[16];    /* "hidden" | "collapsed" | "expanded" */
  bool_t bHasBattery;
  int32 i32BatteryPct;
  uint64 u64VidRxPkts;
  uint64 u64VidFecRec;
  uint64 u64VidDecFrames;
  uint64 u64VidDropFrames;
  uint64 u64IdrReqCnt;
  uint64 u64InTxPkts;
  uint64 u64AudRxUnderrun;
  uint64 u64AudTxPkts;
  uint64 u64AeadErrCnt;
  uint32 u32RttMs;
  uint32 u32FpsAvg;
  uint32 u32TransCnt;
  af_cli_diag_trans_st astTrans[AF_CLI_DIAG_RING_MAX];
} af_cli_diag_snap_st;

/* ---- 4. 平台注入回调表（libaf_client -> viewer/{win,mac,linux}，零 OS 头耦合） ---- */
typedef struct af_cli_plat_ops
{
  /* 密钥环读写删（严格在 AF_LANE_DB 线程调用，绝不在 T_core 阻塞） */
  int (*pfSecretSet)(dm_in const char *pcKey, dm_in const char *pcVal);
  int (*pfSecretGet)(dm_in const char *pcKey, dm_out char *pcBuf, dm_in size_t uCap);
  int (*pfSecretDel)(dm_in const char *pcKey);
  /* 局域网 mDNS 浏览（在 AF_LANE_DEFAULT 线程调用） */
  int (*pfMdnsBrowse)(dm_in uint32 u32TimeoutMs, dm_out af_cli_mdns_item_st *pastOut,
                      dm_in uint32 u32Cap, dm_out uint32 *pu32Count);
  /* 硬件电量与编码能力只读探针 */
  void (*pfProbeCaps)(dm_out af_cli_caps_st *pstCaps);
  /* 本机生物识别鉴权（桌面无硬件或未配置时通过 pcErrCode 返回 "not_available"） */
  int (*pfBiometricAuth)(dm_in const char *pcReason, dm_out char *pcErrCode, dm_in size_t uCap);
  /* 原生串流窗、音视频与 HUD 交互下沉口（libaf_client 触发，平台壳切主线程执行 UI 变更） */
  int (*pfStreamOpen)(dm_in uint64 u64Gen, dm_in const char *pcTitle, dm_in uint16 u16W,
                      dm_in uint16 u16H, dm_in bool_t bChroma444);
  void (*pfStreamClose)(dm_in uint64 u64Gen);
  int (*pfVideoSubmit)(dm_in const af_cli_vid_frame_st *pstFrame);
  int (*pfAudioPlay)(dm_in const af_cli_aud_pcm_st *pstPcm);
  int (*pfAudioMicCtrl)(dm_in bool_t bEnable, dm_in bool_t bLoopbackGuard);
  void (*pfSetHudHitRects)(dm_in const af_cli_hit_rect_st *pastRects, dm_in uint32 u32Cnt);
  void (*pfSetHotkeyInhibit)(dm_in bool_t bEnable);
  /* WebView 反向事件推送（要求内部切至 OS 主线程执行 evalJS） */
  void (*pfUiEvalJs)(dm_in const char *pcTarget, dm_in const char *pcJs);
  /* 命令异步应答回传（req_id + UTF-8 JSON 字符串，由平台壳归还对应 WebView Promise） */
  void (*pfCmdReply)(dm_in uint64 u64ReqId, dm_in const char *pcJson);
  /* G3: 非阻塞请求平台壳在 UI 线程读取本机剪贴板（图片优先，文本次之）并显式推送 */
  void (*pfRequestPasteLocal)(void);
} af_cli_plat_ops_st;

typedef struct af_cli_cfg
{
  const char *pcDataDir;    /* 共享用户数据目录（读 tls-cert.der 与读写 clients.json） */
  const char *pcDeviceName; /* 本机主机名（配对时上报 device_name） */
  af_cli_plat_ops_st stOps;
} af_cli_cfg_st;

/* ---- 5. 唯一对外生命周期与业务 API（全部 <= 5 参，全带 dm_in/dm_out/dm_io） ---- */
int af_client_init(dm_in const af_cli_cfg_st *pstCfg);
int af_client_start(void);
void af_client_stop(void);
void af_client_fini(void);

/* 控台 / HUD WebView 统一异步命令入口（可在 T_ui 线程调用，内部投递至 T_core） */
int af_client_invoke_async(dm_in uint64 u64ReqId, dm_in const char *pcCmd,
                           dm_in const char *pcArgsJson);

/* 平台壳输入/音频/系统事件上行入口（均线程安全，严禁阻塞 T_ui 或 T_aud） */
int af_client_push_input(dm_in const af_cli_in_ev_st *pstEv);
int af_client_push_mic_pcm(dm_in const af_cli_aud_pcm_st *pstPcm);
int af_client_push_clip_png(dm_in const uint8 *pu8Png, dm_in uint32 u32Len);
int af_client_push_clip_text(dm_in const char *pcUtf8, dm_in uint32 u32Len);
void af_client_on_battery_changed(dm_in bool_t bHasBat, dm_in int32 i32Pct, dm_in bool_t bCharging);
void af_client_on_escape_hotkey(void);
void af_client_on_stream_win_closed(dm_in uint64 u64Gen);
void af_client_on_decoder_444_unsupported(dm_in uint64 u64Gen);
void af_client_on_audio_dev_changed(dm_in bool_t bOutputLost, dm_in bool_t bMicLost);
void af_client_req_idr(void);
void af_client_push_text_commit(dm_in const char *pcUtf8);
void af_client_on_power_event(dm_in bool_t bWillSleep);
bool_t af_client_is_use_zh(void);

/* DFX 常驻只读运维快照与动态 L3 开关 */
void af_client_get_diag(dm_out af_cli_diag_snap_st *pstOut);
int af_client_set_trace(dm_in af_cli_trace_mod_et eMod, dm_in uint32 u32Sec);
const af_rt_module_st *af_client_module(void);

#ifdef __cplusplus
}
#endif

#endif /* AF_CLIENT_H */
