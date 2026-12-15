/**
 ******************************************************************************
 * @file    af_plat.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   基础层 macOS 平台纯 C 隔离接口（DD-01 §2.1）。
 ******************************************************************************
 */
#ifndef AF_PLAT_H
#define AF_PLAT_H

#include <dm/type.h>
#include "af_plat_usb.h"
#include <stdatomic.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define AF_DISP_MAX 16u
#define AF_DISP_MODES_MAX 64u
#define AF_SC_DEV_MAX 16u
#define AF_BT_DEV_MAX 32u
#define AF_VD_MODES_MAX 32u
#define AF_PATH_MAX 1024u
#define AF_PLAT_SSH_KEYS_MAX 6u
#define AF_PLAT_SSH_KEY_LEN 1024u

typedef struct af_disp_mode
{
  uint32 u32W;
  uint32 u32H;
  uint32 u32Pw;
  uint32 u32Ph;
  uint32 u32Hz100;
  bool_t bUsable;
} af_disp_mode_st;

typedef struct af_disp_info
{
  uint32 u32Id;
  uint32 u32Vendor;
  uint32 u32Model;
  uint32 u32Serial;
  bool_t bBuiltin;
  uint32 u32MirrorOf;
  af_disp_mode_st stCur;
  bool_t bHasCur;
  /* AF-002 新增：全零初始化保持与既有 mock 100% 兼容 */
  int32 i32X;
  int32 i32Y;
  uint32 u32BoundW;
  uint32 u32BoundH;
  uint32 u32UnitNum;   /* CGDisplayUnitNumber，供 serial==0 同款多屏消歧 */
  bool_t bMain;        /* CGDisplayIsMain */
  bool_t bInactive;    /* !CGDisplayIsActive（0=活跃，兼容旧零初始化测试） */
  bool_t bInMirrorSet; /* CGDisplayIsInMirrorSet */
  char acName[65];     /* 从主线程 NSScreen 锁缓存拷贝，DM 线程绝不碰 AppKit */
  uint8 au8Uuid[16];   /* CG 设备 UUID；用于排除数字 ID 被另一台设备复用 */
} af_disp_info_st;

typedef struct af_plat_disp_origin
{
  uint32 u32DispId;
  int32 i32X;
  int32 i32Y;
  bool_t bUnmirror;  /* DM_TRUE：调 CGConfigureDisplayMirrorOfDisplay(..., kCGNullDirectDisplay) */
  bool_t bSetOrigin; /* DM_TRUE：调 CGConfigureDisplayOrigin(..., i32X, i32Y) */
  uint32 u32MirrorOf; /* 非零：本项是从屏，指向指定的镜像组根 */
} af_plat_disp_origin_st;

typedef struct af_vd_mode_req
{
  uint32 u32W;
  uint32 u32H;
} af_vd_mode_req_st;

typedef struct af_sc_device
{
  char acName[65];
  bool_t bConnected;
} af_sc_device_st;

typedef struct af_bt_device
{
  char acAddr[32];
  char acName[128];
  bool_t bConnected;
  bool_t bBle;
  uint32 u32Major;
} af_bt_device_st;

typedef enum af_bt_auth
{
  AF_BT_AUTH_NOT_DETERMINED = 0,
  AF_BT_AUTH_RESTRICTED = 1,
  AF_BT_AUTH_DENIED = 2,
  AF_BT_AUTH_ALLOWED = 3
} af_bt_auth_et;

typedef enum af_bt_pair_stage
{
  AF_BT_PAIR_IDLE = 0,
  AF_BT_PAIR_SEARCHING,
  AF_BT_PAIR_SEARCHED,
  AF_BT_PAIR_PAIRING,
  AF_BT_PAIR_DONE,
  AF_BT_PAIR_FAILED
} af_bt_pair_stage_et;

typedef struct af_bt_pair_cb_msg
{
  af_bt_pair_stage_et eStage;
  bool_t bHasDev;
  af_bt_device_st stDev;
  char acAddr[32];
  char acCode[32];
  char acMsg[128];
} af_bt_pair_cb_msg_st;

/* 1. 主线程异步投递与系统交互 */
typedef void (*af_main_fn)(dm_io void *pvCtx);
void af_plat_run_on_main(dm_in af_main_fn pfFn, dm_io void *pvCtx);
int af_plat_open_url(dm_in const char *pcUrl);
void af_plat_notify(dm_in const char *pcTitle, dm_in const char *pcBody, dm_in const char *pcTag);

/* 2. 显示器与虚拟屏 */
uint32 af_plat_disp_online(dm_out af_disp_info_st *pastOut, dm_in uint32 u32Cap);
uint32 af_plat_disp_modes(dm_in uint32 u32DispId, dm_out af_disp_mode_st *pastOut,
                          dm_in uint32 u32Cap);
int af_plat_disp_set_mode(dm_in uint32 u32DispId, dm_in const af_disp_mode_st *pstWant,
                          dm_in bool_t bAllowCgsFallback);
bool_t af_plat_disp_can_manage(dm_in const af_disp_info_st *pstDisp);
int af_plat_disp_set_exact_mode(dm_in uint32 u32DispId, dm_in const af_disp_mode_st *pstWant);
typedef void (*af_hidpi_install_cb)(dm_in int iStatus);
int af_plat_disp_add_hidpi(dm_in const af_disp_info_st *pstDisp, dm_in uint32 u32W,
                           dm_in uint32 u32H, dm_in af_hidpi_install_cb pfDone);
int af_plat_disp_set_hidpi_unmirrored(dm_in uint32 u32DispId, dm_in uint32 u32W, dm_in uint32 u32H);
int af_plat_disp_mirror(dm_in uint32 u32DispId, dm_in uint32 u32MasterId);
void af_plat_disp_refresh_names_on_main(void);
int af_plat_disp_apply_layout(dm_in const af_plat_disp_origin_st *pastItems, dm_in uint32 u32Count);
void af_plat_disp_watch_start(dm_in uint uiLinkID);
void af_plat_disp_watch_stop(void);

int af_plat_vd_create(dm_in uint32 u32Serial, dm_in uint32 u32MaxPw, dm_in uint32 u32MaxPh,
                      dm_in const af_vd_mode_req_st *pastModes, dm_in uint32 u32Count,
                      dm_out uint32 *pu32DispId, dm_out uint64 *pu64Handle);
int af_plat_vd_apply(dm_in uint64 u64Handle, dm_in const af_vd_mode_req_st *pastModes,
                     dm_in uint32 u32Count);
void af_plat_vd_destroy(dm_in uint64 u64Handle);
void af_plat_vd_destroy_all(void);

/* 3. 随航（主线程调用） */
int af_plat_sc_check_signatures(void); /* debug 启动校验 SidecarCore 方法签名 */
uint32 af_plat_sc_list(dm_out af_sc_device_st *pastOut, dm_in uint32 u32Cap);
int af_plat_sc_connect(dm_in const char *pcName, dm_out char *pcErr, dm_in size_t uErrCap);
int af_plat_sc_disconnect(dm_in const char *pcName, dm_out char *pcErr, dm_in size_t uErrCap);

/* 4. 电源与屏保 */
int af_plat_power_hold(dm_in bool_t bHold);
int af_plat_screensaver_get(dm_out int *piSec, dm_out bool_t *pbExists);
int af_plat_screensaver_set(dm_in int iSec);
int af_plat_screensaver_delete(void);

/* 5. 蓝牙 */
af_bt_auth_et af_plat_bt_auth(void);
uint32 af_plat_bt_paired(dm_out af_bt_device_st *pastOut, dm_in uint32 u32Cap);
bool_t af_plat_bt_is_connected(dm_in const char *pcAddr);
int af_plat_bt_connect(dm_in const char *pcAddr);
int af_plat_bt_disconnect(dm_in const char *pcAddr);
int af_plat_bt_pair_search(dm_in uint uiCbLinkID);
int af_plat_bt_pair_start(dm_in const char *pcAddr, dm_in uint uiCbLinkID);
void af_plat_bt_pair_cancel(void);

/* 6. Bonjour、OS、WebView */
int af_plat_bonjour_start(dm_in const char *pcName, dm_in uint16 u16Port);
void af_plat_bonjour_stop(void);
int af_plat_od_verify(dm_in const char *pcUser, dm_in const char *pcPass);
bool_t af_plat_keychain_has_legacy_pw(void);
void af_plat_keychain_del_legacy_pw(void);
void af_plat_current_user(dm_out char *pcBuf, dm_in size_t uCap);
void af_plat_host_name(dm_out char *pcBuf, dm_in size_t uCap);
int af_plat_run_cmd_cancellable(dm_in const char *const *ppcArgv, dm_in const char *pcStdin,
                                dm_in const _Atomic bool_t *pbCancel, dm_out char *pcOut,
                                dm_in size_t uOutCap, dm_in uint32 u32TimeoutMs,
                                dm_out int *piExitCode);
void af_plat_webview_force_close(dm_io void *pvWebView);

/* 7. 全局退出标志 */
extern _Atomic bool_t g_bAfQuitting;
extern _Atomic bool_t g_bAfQuitRequested;

/* 8. v0.6 直连串流、实时注入、权限与安全输入平台原语（DD v2.1 §6，全部 <= 5 参） */
typedef struct af_rect_f
{
  double dX;
  double dY;
  double dW;
  double dH;
} af_rect_f_st;

typedef struct af_inject_mouse
{
  double dX;
  double dY;
  int32 i32DeltaX;
  int32 i32DeltaY;
  uint8 u8Kind; /* 0=move, 1=down, 2=up, 3=drag */
  uint8 u8Btn;  /* 0=L, 1=R, 2=M */
  uint64 u64Flags;
} af_inject_mouse_st;

typedef struct af_inject_pencil
{
  double dX;
  double dY;
  float fPressure;
  float fTiltX;
  float fTiltY;
  uint8 u8Phase; /* 0=hover, 1=down, 2=move, 3=up, 4=cancel */
  bool_t bEnterProx;
  bool_t bExitProx;
  uint64 u64Flags;
} af_inject_pencil_st;

typedef struct af_inject_touch
{
  double dX;
  double dY;
  uint8 u8ContactId; /* 0..9 */
  uint8 u8Phase;     /* 0=down, 1=move, 2=up, 3=cancel */
} af_inject_touch_st;

typedef struct af_plat_vid_frame
{
  uint64 u64Gen;
  uint32 u32Flags;
  uint64 u64CaptureUs;
  uint8 *pu8Data; /* dm_malloc_tag(..., AF_TAG_STREAM_FRAME)，所有权移交回调 */
  uint32 u32Len;
} af_plat_vid_frame_st;

typedef void (*af_plat_vid_frame_cb)(dm_in const af_plat_vid_frame_st *pstFrame, dm_io void *pvUser);
typedef void (*af_plat_vid_stop_cb)(dm_in uint64 u64Gen, dm_in int iReason, dm_io void *pvUser);

typedef struct af_video_view
{
  uint32 u32DispId;       /* 此帧实际采集的 SCDisplay */
  af_rect_f_st stBounds;  /* 源屏的全局逻辑点 */
  af_rect_f_st stContent; /* 实际 destinationRect 除以编码帧宽高 */
} af_video_view_st;

typedef void (*af_video_source_cb)(dm_in uint64 u64Gen, dm_in uint64 u64Revision, dm_in int iStatus,
                                   dm_in const af_video_view_st *pstView, dm_io void *pvUser);
bool_t af_plat_video_view(dm_in uint32 u32DispId, dm_in const af_rect_f_st *pstBounds,
                          dm_in uint16 u16W, dm_in uint16 u16H, dm_out af_video_view_st *pstView);

typedef struct af_plat_stream_cfg
{
  uint64 u64Gen;
  uint32 u32DispId;
  uint16 u16EncW;
  uint16 u16EncH;
  uint16 u16Fps;
  bool_t bChroma444;
  bool_t bNoCursor;
  af_plat_vid_frame_cb pfOnFrame;
  af_plat_vid_stop_cb pfOnStopped;
  void *pvUser;
  uint64 u64Revision;
  af_video_source_cb pfOnSource;
} af_plat_stream_cfg_st;

bool_t af_plat_perm_screen_capture(void);
bool_t af_plat_perm_accessibility(void);
void af_plat_request_screen_capture(void);
void af_plat_request_accessibility(void);
bool_t af_plat_disp_bounds(dm_in uint32 u32DispId, dm_out af_rect_f_st *pstOut);
bool_t af_plat_cursor_pos(dm_out double *pdX, dm_out double *pdY);
bool_t af_plat_is_secure_input(void);
bool_t af_plat_is_screen_locked(void);
int af_plat_unlock_session(dm_in const char *pcPassword);
bool_t af_plat_hevc444_supported(void);
uint16 af_plat_disp_max_fps(dm_in uint32 u32DispId);

int af_plat_stream_start(dm_in const af_plat_stream_cfg_st *pstCfg, dm_out bool_t *pbEff444,
                         dm_out bool_t *pbEffNoCursor);
void af_plat_stream_stop_async(dm_in uint64 u64Gen, dm_in af_plat_vid_stop_cb pfOnDone,
                               dm_io void *pvUser);
void af_plat_stream_stop_sync(void);
void af_plat_stream_force_idr(dm_in uint64 u64Gen);
void af_plat_stream_switch_disp(dm_in uint64 u64Gen, dm_in uint32 u32NewDispId);
void af_plat_stream_switch_source(dm_in uint64 u64Gen, dm_in uint32 u32NewDispId,
                                  dm_in uint64 u64Revision);
void af_plat_stream_set_bitrate(dm_in uint64 u64Gen, dm_in uint32 u32AvgBps);
void af_plat_stream_note_remote_input(void);

void af_plat_inject_mouse(dm_in const af_inject_mouse_st *pstEv);
void af_plat_inject_scroll(dm_in int32 i32Dx, dm_in int32 i32Dy, dm_in uint64 u64Flags);
void af_plat_inject_key(dm_in uint16 u16HidUsage, dm_in bool_t bDown, dm_io uint64 *pu64Flags);
void af_plat_inject_pencil(dm_in const af_inject_pencil_st *pstEv);
void af_plat_inject_touch(dm_in const af_inject_touch_st *pstEv);
void af_plat_inject_unicode(dm_in const uint16 *pu16Units, dm_in size_t uCount);
void af_plat_inject_flags(dm_in uint64 u64Flags);
int af_plat_hid_to_vk(dm_in uint16 u16HidUsage);

/* 9. 跨平台宿主能力与基础 OS 原语（AF-013 新增，均 <= 5 参） */
typedef struct af_plat_env_info
{
  bool_t bAgent;
  bool_t bFw;
  bool_t bFileVault;
  bool_t bRemoteLogin;
  bool_t bAutoLogin;
  bool_t bAutoRestart;
  bool_t bPermSc;
  bool_t bPermAx;
  char acUser[64];
  uint32 u32SshKeyCnt;
  char aacSshKeys[AF_PLAT_SSH_KEYS_MAX][AF_PLAT_SSH_KEY_LEN];
} af_plat_env_info_st;

void af_plat_early_init(dm_in int argc, dm_in char **argv);
const char *af_plat_host_os(void);
bool_t af_plat_has_sidecar(void);
bool_t af_plat_has_virtual_display(void);
bool_t af_plat_has_bt_keyboard(void);
bool_t af_plat_has_native_touch(void);
int af_plat_default_data_dir(dm_out char *pcBuf, dm_in size_t uCap);
int af_plat_exe_path(dm_out char *pcBuf, dm_in size_t uCap);
int af_plat_mkdir_private(dm_in const char *pcDir);
int af_plat_write_atomic(dm_in const char *pcPath, dm_in const void *pvData, dm_in size_t uLen);
int af_plat_read_file(dm_in const char *pcPath, dm_in size_t uMaxBytes, dm_out uint8 **ppu8Out,
                      dm_out size_t *puLen);
bool_t af_plat_file_exists(dm_in const char *pcPath);
int af_plat_file_rename(dm_in const char *pcOld, dm_in const char *pcNew);
int af_plat_strcasecmp(dm_in const char *pcA, dm_in const char *pcB);
bool_t af_plat_localtime(dm_in uint64 u64EpochSec, dm_out int *piYear, dm_out int *piMon,
                         dm_out int *piDay);
bool_t af_plat_is_elevated(void);
bool_t af_plat_is_local_system(void);
void af_plat_set_data_dir_override(dm_in const char *pcDir);
int af_plat_service_cmd(dm_in int argc, dm_in char **argv);
uint32 af_plat_user_id(void);
int af_plat_env_probe(dm_in const char *pcExe, dm_in const _Atomic bool_t *pbCancel,
                      dm_out af_plat_env_info_st *pstOut);
int af_plat_system_restart(void);
int af_plat_tcp_probe(dm_in const char *pcIp, dm_in uint16 u16Port, dm_in uint32 u32TimeoutMs,
                      dm_in const _Atomic bool_t *pbCancel);

/* 壳层 -> L1 反向注入契约（声明在 af_plat.h，Mac 下为 no-op，严守 L1 绝不引用 shell/） */
typedef struct af_plat_ui_hooks
{
  void (*pfWakeMain)(void);
  void (*pfTrayNotify)(dm_in const char *pcTitle, dm_in const char *pcBody, dm_in const char *pcTag);
  void (*pfWebViewClose)(dm_io void *pvWebView);
} af_plat_ui_hooks_st;

void af_plat_set_ui_hooks(dm_in const af_plat_ui_hooks_st *pstHooks);
void af_plat_drain_main_queue(void);
void af_plat_notify_disp_changed(void);

/* 10. AF-016 系统音频采集与热插拔监听平台原语（均 <= 2 参） */
typedef enum af_plat_aud_ev
{
  AF_PLAT_AUD_EV_DISCONTINUITY = 1,
  AF_PLAT_AUD_EV_DEV_READY = 2,
  AF_PLAT_AUD_EV_DEV_LOST = 3
} af_plat_aud_ev_et;

typedef struct af_plat_aud_frame
{
  const int16 *pi16Pcm; /* interleaved 48kHz stereo S16LE, u32Frames * 2 samples */
  uint32 u32Frames;     /* 固定 960 (20ms) */
  uint64 u64CaptureUs;  /* dm_hrtime()/1000 同源首样本采集时间 */
  bool_t bSilent;
  bool_t bDiscontinuity;
} af_plat_aud_frame_st;

typedef void (*af_plat_aud_pcm_cb)(dm_in const af_plat_aud_frame_st *pstFrame, dm_io void *pvUser);
typedef void (*af_plat_aud_ev_cb)(dm_in af_plat_aud_ev_et eEv, dm_io void *pvUser);

typedef struct af_plat_aud_cfg
{
  uint32 u32SampleRate;   /* 48000 */
  uint8 u8Channels;       /* 2 */
  uint16 u16FrameSamples; /* 960 */
  af_plat_aud_pcm_cb pfOnPcm;
  af_plat_aud_ev_cb pfOnEv;
  void *pvUser;
} af_plat_aud_cfg_st;

bool_t af_plat_audio_is_available(void);
int af_plat_audio_start(dm_in const af_plat_aud_cfg_st *pstCfg);
void af_plat_audio_stop(void);
int af_plat_audio_watch_start(dm_in af_plat_aud_ev_cb pfOnEv, dm_io void *pvUser);
void af_plat_audio_watch_stop(void);

/* 11. AF-064 跨平台剪贴板写入 PNG 图片（均 <= 5 参） */
typedef int (*af_plat_clip_png_fn)(dm_in const uint8 *pu8Png, dm_in uint32 u32Len);
void af_plat_set_clip_hook(dm_in af_plat_clip_png_fn pfFn);
int af_plat_clipboard_set_png(dm_in const uint8 *pu8Png, dm_in uint32 u32Len);

/* 12. AF-094 跨平台输入/视频只读诊断快照与 L3 追踪契约（均 <= 2 参，零敏感凭据） */
typedef struct af_plat_input_diag
{
  uint64 u64MouseEv;     /* 鼠标移动/按下/抬起/拖动总注入次数 */
  uint64 u64DragEv;      /* 鼠标/触控拖动事件次数 */
  uint64 u64ScrollEv;    /* 滚轮注入次数 */
  uint64 u64KeyEv;       /* 键盘与 Unicode 注入次数 */
  uint64 u64TouchEv;     /* 触控事件注入次数 */
  uint64 u64InjectFail;  /* 注入失败次数（CGEvent/SendInput/libei 失败或无 AX 权限） */
  uint64 u64OverlaySkip; /* 跳过全屏/无标题叠加窗次数（Mac 触控） */
  uint64 u64AxPenetrate; /* AX-PID 跨层穿透次数（Mac 触控） */
  bool_t bTraceActive;   /* 平台输入 L3 追踪当前是否处于开启态 */
} af_plat_input_diag_st;

typedef struct af_plat_stream_diag
{
  uint64 u64FramesCap;  /* 平台采集回调收帧总数 */
  uint64 u64FramesEnc;  /* 平台送编/输出编码帧总数 */
  uint64 u64FramesDrop; /* 平台采集/编码丢弃帧总数 */
  uint64 u64IdrReq;     /* 请求 IDR 关键帧次数 */
  uint64 u64IdrOut;     /* 实际输出 IDR 关键帧次数 */
  uint64 u64IdleSharp;  /* 清晰补帧/静止提锐次数 */
  uint64 u64SwitchCnt;  /* 切源/切屏/桌面切换次数 */
  uint64 u64ErrCnt;     /* 采集/编码/Portal 异常次数 */
  uint32 u32EncW;       /* 当前编码宽度（像素） */
  uint32 u32EncH;       /* 当前编码高度（像素） */
  bool_t bActive;       /* 当前平台采集编码流是否处于运行态 */
  bool_t bChroma444;    /* 当前实际生效 4:4:4 色彩采样状态 */
} af_plat_stream_diag_st;

typedef void (*af_plat_input_diag_fn)(dm_out af_plat_input_diag_st *pstOut);
typedef void (*af_plat_stream_diag_fn)(dm_out af_plat_stream_diag_st *pstOut);
typedef int (*af_plat_trace_set_fn)(dm_in const char *pcTarget, dm_in uint32 u32Sec);

typedef struct af_plat_diag_ops
{
  af_plat_input_diag_fn pfInputDiag;
  af_plat_stream_diag_fn pfStreamDiag;
  af_plat_trace_set_fn pfTraceSet;
} af_plat_diag_ops_st;

void af_plat_input_diag_get(dm_out af_plat_input_diag_st *pstOut);
void af_plat_stream_diag_get(dm_out af_plat_stream_diag_st *pstOut);
int af_plat_trace_set(dm_in const char *pcTarget, dm_in uint32 u32Sec);

#ifdef __cplusplus
}
#endif

#endif /* AF_PLAT_H */
