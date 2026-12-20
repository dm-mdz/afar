/**
 ******************************************************************************
 * @file    af_win_int.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Windows 平台层内部共享头（仅 src/plat/win/ 内包含，绝不向外泄露 <windows.h>）。
 ******************************************************************************
 */
#ifndef AF_WIN_INT_H
#define AF_WIN_INT_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <dm.h>
#include <dm/fs_util.h>
#include <dm/log.h>
#include <dm/mem.h>
#include "af_modules.h"
#include "plat/af_plat.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* Windows WGC 抓屏打开结果（与 af_win_stream.c 共享，保证 <= 5 参） */
typedef struct af_win_wgc_open_res
{
  uint32 u32W;
  uint32 u32H;
  bool_t bEffNoCursor;
} af_win_wgc_open_res_st;

#define AF_WIN_YUV_RING          6u
#define AF_WIN_DEFAULT_BPS       AF_DEFAULT_BITRATE_BPS
#define AF_WIN_HEVC_PS_MAX       512u
#define AF_WIN_IDLE_SHARP_US     150000ULL
#define AF_WIN_SHARP_MAX_WAIT_US 250000ULL
#define AF_WIN_MF_ABS_MAX_BPS      40000000u
#define AF_WIN_MF_NORM_MAX_QP      30u
#define AF_WIN_MF_NORM_QUALITY     82u
#define AF_WIN_MF_QUALITY_VS_SPEED 0u

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11VideoDevice;
struct ID3D11VideoContext;
struct ID3D11VideoProcessorEnumerator;
struct ID3D11VideoProcessor;
struct ID3D11Texture2D;
struct ID3D11VideoProcessorInputView;
struct ID3D11VideoProcessorOutputView;
struct IDXGIOutputDuplication;
struct DXGI_OUTDUPL_FRAME_INFO;

typedef struct af_win_mf_enc af_win_mf_enc_st;
typedef struct af_win_cursor_ctx af_win_cursor_ctx_st;
typedef struct af_win_wgc_ctx af_win_wgc_ctx_st;
typedef struct af_win_ayuv_ctx af_win_ayuv_ctx_st;
typedef struct af_win_cap_worker af_win_cap_worker_st;

/* AF-047 Windows 抓屏与桌面切换纯 C 状态机契约 */
typedef enum af_win_cap_event
{
  AF_CAP_EV_NONE = 0,
  AF_CAP_EV_FRAME = 1,
  AF_CAP_EV_TIMEOUT = 2,
  AF_CAP_EV_DESK_CHG = 3,
  AF_CAP_EV_CAP_ERR = 4,
  AF_CAP_EV_SIZE_CHG = 5,
  AF_CAP_EV_TDR = 6,
  AF_CAP_EV_MF_FATAL = 7,
  AF_CAP_EV_WGC_NON_DEF = 8,
  AF_CAP_EV_WGC_FALLBACK = 9
} af_win_cap_event_et;

typedef enum af_win_cap_action
{
  AF_CAP_ACT_CONTINUE = 0,
  AF_CAP_ACT_RESTART_WORKER = 1,
  AF_CAP_ACT_REBUILD_PIPE = 2,
  AF_CAP_ACT_FALLBACK_WGC = 3,
  AF_CAP_ACT_FATAL_STOP = 4
} af_win_cap_action_et;

typedef struct af_win_cap_fsm
{
  uint32 u32TdrFails;
  uint32 u32MaxTdrFails;
  bool_t bUseWgc;
} af_win_cap_fsm_st;

typedef struct af_win_mf_cfg
{
  struct ID3D11Device *pD3dDev;
  LUID stAdapterLuid;
  uint16 u16EncW;
  uint16 u16EncH;
  uint16 u16Fps;
  bool_t bTry444;
  bool_t bForce420;
  uint32 u32AvgBps;
  uint32 u32MaxBps;
} af_win_mf_cfg_st;

typedef struct af_win_hevc_ps_cache
{
  uint8 au8Vps[AF_WIN_HEVC_PS_MAX];
  uint16 u16VpsLen;
  uint8 au8Sps[AF_WIN_HEVC_PS_MAX];
  uint16 u16SpsLen;
  uint8 au8Pps[AF_WIN_HEVC_PS_MAX];
  uint16 u16PpsLen;
} af_win_hevc_ps_cache_st;

typedef struct af_win_hevc_conv_in
{
  const uint8 *pu8AnnexB;
  size_t uLen;
  uint16 u16EncW;
  uint16 u16EncH;
  bool_t bCleanPoint;
  bool_t bChroma444;
  uint32 u32ExtraFlags;
} af_win_hevc_conv_in_st;

typedef struct af_win_hevc_conv_out
{
  uint8 *pu8Config;
  uint32 u32ConfigLen;
  uint32 u32ConfigFlags;
  uint8 *pu8Hvcc;
  uint32 u32HvccLen;
  uint32 u32FrameFlags;
  bool_t bIsKey;
} af_win_hevc_conv_out_st;

typedef struct af_win_cap_step_res
{
  bool_t bGotFrame;
  af_win_cap_action_et eAct;
  bool_t bIsTdr;
  bool_t bDeskChg;
} af_win_cap_step_res_st;

typedef unsigned(__stdcall *af_win_thread_fn)(void *pvArg);

typedef struct af_win_pipe_cap
{
  struct ID3D11Device *pCapDev;
  struct ID3D11DeviceContext *pCapCtx;
  struct ID3D11Texture2D *pRawDeskTex;
  struct ID3D11Texture2D *pCapSharedTex;
  struct IDXGIKeyedMutex *pCapMutex;
  af_win_cap_worker_st *pstCapWk;
  af_win_wgc_ctx_st *pstWgc;
  af_win_cap_fsm_st stFsm;
  HANDLE hMainWakeEv;
  const _Atomic bool_t *pbPauseCap;
  LUID stLuid;
  HMONITOR hMon;
  WCHAR awcDev[CCHDEVICENAME];
  uint32 u32DispId;
  uint32 u32SrcW;
  uint32 u32SrcH;
  uint32 u32TdrFails;
  uint32 u32WorkerRetryStreak;
  bool_t bUseWgc;
  bool_t bLastTdr;
  uint64 u64SeenCapSeq;
  uint64 u64WgcDeskChkMs;
} af_win_pipe_cap_st;

typedef struct af_win_pipe_enc
{
  struct ID3D11Device *pEncDev;
  struct ID3D11DeviceContext *pEncCtx;
  struct ID3D11VideoDevice *pVDev;
  struct ID3D11VideoContext *pVCtx;
  struct ID3D11VideoProcessorEnumerator *pVpEnum;
  struct ID3D11VideoProcessor *pVp;
  struct ID3D11Texture2D *pEncSharedTex;
  struct IDXGIKeyedMutex *pEncMutex;
  HANDLE hSharedHandle;
  struct ID3D11VideoProcessorInputView *pVpInView;
  struct ID3D11Texture2D *apYuvTex[AF_WIN_YUV_RING];
  struct ID3D11VideoProcessorOutputView *apVpOutView[AF_WIN_YUV_RING];
  af_win_ayuv_ctx_st *pstAyuv;
  af_win_mf_enc_st *pstMf;
  HANDLE hDrainStopEv;
  HANDLE hDrainTh;
  uint32 u32CurBps;
  uint32 u32YuvIdx;
  uint32 u32LastYuv;
  uint16 u16EncW;
  uint16 u16EncH;
  bool_t bEff444;
  bool_t bHasYuv;
} af_win_pipe_enc_st;

typedef struct af_win_pipe_pace
{
  uint16 u16Fps;
  bool_t bDirtyPending;
  bool_t bIdleArmed;
  bool_t bSharpActive;
  bool_t bDeskSettlePending;
  bool_t bDeskChgPending;
  uint64 u64LastEncUs;
  uint64 u64IdleAtUs;
  uint64 u64SharpDeadlineUs;
} af_win_pipe_pace_st;

typedef enum af_win_sharp_trigger
{
  AF_WIN_SHARP_NONE = 0,
  AF_WIN_SHARP_IDLE = 1,
  AF_WIN_SHARP_BOUNDED = 2
} af_win_sharp_trigger_et;

typedef struct af_win_stream_diag
{
  _Atomic uint64 u64FramesEnc;
  _Atomic uint64 u64IdrReq;
  _Atomic uint64 u64IdrOut;
  _Atomic uint64 u64IdrMiss;
  _Atomic uint64 u64IdleSharp;
  _Atomic uint64 u64SharpBounded;
  _Atomic uint64 u64KeepSharpTiny;
  _Atomic uint64 u64DeskSwitches;
  _Atomic uint64 u64DeskSettles;
  _Atomic uint64 u64MfFlushes;
  _Atomic uint64 u64MfFlushFails;
  _Atomic uint64 u64DeskSwStartUs;
} af_win_stream_diag_st;

typedef struct af_win_stream_diag_snap
{
  uint64 u64FramesEnc;
  uint64 u64IdrReq;
  uint64 u64IdrOut;
  uint64 u64IdrMiss;
  uint64 u64IdleSharp;
  uint64 u64SharpBounded;
  uint64 u64KeepSharpTiny;
  uint64 u64DeskSwitches;
  uint64 u64DeskSettles;
  uint64 u64MfFlushes;
  uint64 u64MfFlushFails;
} af_win_stream_diag_snap_st;

typedef struct af_win_pipe_cur
{
  bool_t bNoCursor;
  bool_t bEffNoCursor;
  bool_t bHasCurPt;
  bool_t bLastDrawCur;
  POINT stLastCurPt;
  uint32 u32LastCurFlags;
} af_win_pipe_cur_st;

typedef struct af_win_pipe
{
  af_win_pipe_cap_st stCap;
  af_win_pipe_enc_st stEnc;
  af_win_pipe_pace_st stPace;
  af_win_pipe_cur_st stCur;
  af_win_stream_diag_st stDiag;
} af_win_pipe_st;

typedef struct af_win_pipe_init
{
  uint32 u32DispId;
  const af_plat_stream_cfg_st *pstCfg;
  bool_t bRecomputeEnc;
  bool_t bForceWgc;
  bool_t bForce420;
  af_win_thread_fn pfDrainFn;
  HANDLE hMainWakeEv;
  const _Atomic bool_t *pbPauseCap;
  uint16 *pu16OutEncW;
  uint16 *pu16OutEncH;
} af_win_pipe_init_st;

/* Windows 平台层共享辅助函数声明（W0/W1/W2 内部协作，<= 5 参） */
int af_win_utf8_to_wide(dm_in const char *pcUtf8, dm_out wchar_t *pwcOut, dm_in size_t uCap);
int af_win_wide_to_utf8(dm_in const wchar_t *pwcIn, dm_out char *pcOut, dm_in size_t uCap);
void af_win_calc_enc_size(dm_in uint32 u32SrcW, dm_in uint32 u32SrcH,
                          dm_out uint16 *pu16EncW, dm_out uint16 *pu16EncH);
bool_t af_win_disp_resolve(dm_in uint32 u32DispId, dm_out HMONITOR *phMon,
                           dm_out WCHAR awcDev[CCHDEVICENAME], dm_out LUID *pstLuid,
                           dm_out RECT *pstRect);
af_win_cursor_ctx_st *af_win_cursor_create(void);
void af_win_cursor_destroy(dm_io af_win_cursor_ctx_st *pstC);
int af_win_cursor_update_dxgi(dm_io af_win_cursor_ctx_st *pstC,
                              dm_io struct IDXGIOutputDuplication *pDupl,
                              dm_in const struct DXGI_OUTDUPL_FRAME_INFO *pstFi);
void af_win_cursor_draw_d3d(dm_io af_win_cursor_ctx_st *pstC, dm_io struct ID3D11Device *pDev,
                            dm_io struct ID3D11DeviceContext *pCtx,
                            dm_io struct ID3D11Texture2D *pDeskTex);
int af_win_wgc_open(dm_io struct ID3D11Device *pD3dDev, dm_in HMONITOR hMon,
                    dm_in bool_t bNoCursor, dm_out af_win_wgc_ctx_st **ppOut,
                    dm_out af_win_wgc_open_res_st *pstRes);
int af_win_wgc_acquire(dm_io af_win_wgc_ctx_st *pstWgc, dm_io struct ID3D11DeviceContext *pCtx,
                       dm_io struct ID3D11Texture2D *pDstTex, dm_in uint32 u32TimeoutMs,
                       dm_out bool_t *pbSizeChanged);
void af_win_wgc_close(dm_io af_win_wgc_ctx_st *pstWgc);
#define AF_WIN_MF_FLAG_KEEP_SHARP 0x80000000u

int af_win_mf_open(dm_in const af_win_mf_cfg_st *pstCfg, dm_out af_win_mf_enc_st **ppOut,
                   dm_out bool_t *pbEff444);
int af_win_mf_submit(dm_io af_win_mf_enc_st *pstEnc, dm_io struct ID3D11Texture2D *pTex,
                     dm_in uint64 u64CapUs, dm_in bool_t bForceKey, dm_in uint32 u32ExtraFlags);
int af_win_mf_flush(dm_io af_win_mf_enc_st *pstEnc);
void af_win_mf_close(dm_io af_win_mf_enc_st *pstEnc);
HANDLE af_win_mf_in_event(dm_in const af_win_mf_enc_st *pstEnc);
HANDLE af_win_mf_out_event(dm_in const af_win_mf_enc_st *pstEnc);
void af_win_mf_set_bitrate(dm_io af_win_mf_enc_st *pstEnc, dm_in uint32 u32AvgBps);
int af_win_mf_drain(dm_io af_win_mf_enc_st *pstEnc, dm_in af_plat_vid_frame_cb pfOnFrame,
                    dm_in uint64 u64Gen, dm_io void *pvUser);
bool_t af_win_mf_is_fatal(dm_in const af_win_mf_enc_st *pstEnc);
void af_win_mf_get_stats(dm_in const af_win_mf_enc_st *pstEnc, dm_out uint64 *pu64IdrOut,
                         dm_out uint64 *pu64IdrMiss);
bool_t af_win_warn_allow(dm_io _Atomic uint64 *pu64LastMs);
void af_win_mf_emit_out(dm_in const af_win_hevc_conv_out_st *pstOut, dm_in uint64 u64Gen,
                        dm_in uint64 u64CapUs, dm_in af_plat_vid_frame_cb pfOnFrame,
                        dm_io void *pvUser);
void af_win_mf_record_idr_outcome(dm_in bool_t bWantIdr, dm_in uint32 u32FrameFlags,
                                  dm_io _Atomic uint64 *pu64IdrOut,
                                  dm_io _Atomic uint64 *pu64IdrMiss,
                                  dm_io _Atomic uint64 *pu64WarnMs);
int af_win_mf_token_commit(dm_io _Atomic uint32 *pu32Need, dm_in uint32 u32Prev, dm_in HRESULT hr);
uint32 af_win_mf_cqp_for_bps(dm_in uint32 u32BaseAvgBps);
uint64 af_win_mf_pack_qp(dm_in uint32 u32Qp);
void af_win_disable_power_throttling(void);
bool_t af_win_is_local_system(void);
bool_t af_win_repair_private_acl(dm_in const char *pcPath, dm_in bool_t bDir);
bool_t af_win_attach_input_desktop_ex(dm_out bool_t *pbIsDefaultOut, dm_out wchar_t *pwcNameOut,
                                      dm_in size_t uNameCap);
bool_t af_win_input_desktop_name(dm_out wchar_t *pwcNameOut, dm_in size_t uNameCap);
bool_t af_win_input_desktop_is_default(void);
UINT af_win_send_input_clean_thread(dm_in UINT uCount, dm_in const INPUT *pstInputs);
void af_win_sec_inject_shutdown(void);
typedef UINT (*af_win_sec_send_hook_fn)(dm_in UINT uCount, dm_in const INPUT *pstInputs);
typedef bool_t (*af_win_sec_desk_hook_fn)(dm_out wchar_t *pwcNameOut, dm_in size_t uNameCap);
void af_win_sec_inject_set_hooks(dm_in af_win_sec_send_hook_fn pfSend,
                                 dm_in af_win_sec_desk_hook_fn pfDesk);
void af_win_sec_inject_get_stats(dm_out uint32 *pu32Spawns, dm_out uint32 *pu32LastTid,
                                 dm_out bool_t *pbRunning);
#define AF_WIN_SVC_NAME       L"AfarService"
#define AF_WIN_SVC_DISP_NAME  L"Afar Remote Display Service"
#define AF_WIN_SVC_DESC       L"Provides persistent remote display streaming and UAC/Lockscreen input support for Afar."
#define AF_WIN_SVC_NO_SESSION 0xFFFFFFFFu

typedef enum af_win_svc_act
{
  AF_WIN_SVC_ACT_NONE = 0,
  AF_WIN_SVC_ACT_INSTALL,
  AF_WIN_SVC_ACT_UNINSTALL,
  AF_WIN_SVC_ACT_START,
  AF_WIN_SVC_ACT_STOP,
  AF_WIN_SVC_ACT_STATUS,
  AF_WIN_SVC_ACT_RUN
} af_win_svc_act_et;

void af_win_svc_set_stop_event(dm_in uintptr_t uHandle);
HANDLE af_win_svc_stop_event(void);
void af_win_svc_sanitize_path(dm_in const char *pcIn, dm_out char *pcOut, dm_in size_t uCap);
int af_win_svc_read_reg_dir(dm_out char *pcOut, dm_in size_t uCap);
int af_win_svc_write_reg_dir(dm_in const char *pcDir);
int af_win_svc_cmd_exec(dm_in int iAct, dm_in const char *pcExplicitDir);
int af_win_hevc_ps_feed_annexb(dm_io af_win_hevc_ps_cache_st *pstPs, dm_in const uint8 *pu8Data,
                               dm_in size_t uLen);
int af_win_hevc_convert_annexb(dm_io af_win_hevc_ps_cache_st *pstPs,
                               dm_in const af_win_hevc_conv_in_st *pstIn,
                               dm_out af_win_hevc_conv_out_st *pstOut);
bool_t af_win_hevc_sps_is_444(dm_in const uint8 *pu8AnnexB, dm_in uint32 u32Len);
bool_t af_win_ayuv_supported(dm_io struct ID3D11Device *pDev);
int af_win_ayuv_create(dm_io struct ID3D11Device *pDev, dm_io struct ID3D11Texture2D *pSrcTex,
                       dm_in uint16 u16EncW, dm_in uint16 u16EncH,
                       dm_out af_win_ayuv_ctx_st **ppOut);
bool_t af_win_ayuv_blt(dm_io af_win_ayuv_ctx_st *pstC, dm_io struct ID3D11DeviceContext *pCtx,
                       dm_io struct ID3D11Texture2D *pDstAyuvTex);
void af_win_ayuv_destroy(dm_io af_win_ayuv_ctx_st *pstC);
struct IDXGIAdapter1;
struct IDXGIOutput1;
void af_win_pipe_rel(dm_io void **ppObj);
HRESULT af_win_pipe_find_adapter_output(dm_in const WCHAR *pwcDev,
                                        dm_out struct IDXGIAdapter1 **ppAdp,
                                        dm_out struct IDXGIOutput1 **ppOut1, dm_out LUID *pstLuid);
int af_win_pipe_open_wgc(dm_io af_win_pipe_st *pstP, dm_io struct IDXGIAdapter1 *pAdp);
int af_win_pipe_bind_wgc_shared(dm_io af_win_pipe_st *pstP);
void af_win_pipe_release_wgc(dm_io af_win_pipe_st *pstP);
void af_win_pipe_release_all(dm_io af_win_pipe_st *pstP);
int af_win_pipe_init_all(dm_io af_win_pipe_st *pstP, dm_in const af_win_pipe_init_st *pstInit);
int af_win_pipe_restart_cap_worker(dm_io af_win_pipe_st *pstP, dm_out af_win_cap_event_et *peEvOut);
bool_t af_win_pipe_upload_shared(dm_io af_win_pipe_st *pstP, dm_io struct ID3D11Texture2D *pSrcTex);
bool_t af_win_pipe_calc_dst_rect(dm_in uint32 u32SrcW, dm_in uint32 u32SrcH, dm_in uint16 u16EncW,
                                 dm_in uint16 u16EncH, dm_out RECT *pstDstOut);
bool_t af_win_pipe_blt_yuv(dm_io af_win_pipe_st *pstP, dm_in uint32 u32Slot);
uint64 af_win_pipe_min_us(dm_in const af_win_pipe_st *pstP);
uint64 af_win_pipe_gate_us(dm_in const af_win_pipe_st *pstP);
uint64 af_win_pipe_flush_delay_us(dm_in const af_win_pipe_st *pstP);
uint32 af_win_pipe_wait_ms(dm_in const af_win_pipe_st *pstP);
af_win_cap_event_et af_win_cap_classify_hr(dm_in HRESULT hrErr);
af_win_cap_action_et af_win_cap_fsm_step(dm_io af_win_cap_fsm_st *pstFsm,
                                         dm_in af_win_cap_event_et eEv, dm_in HRESULT hrErr,
                                         dm_in bool_t bDeskChanged);
int af_win_cap_worker_start(dm_io af_win_pipe_st *pstP, dm_out af_win_cap_event_et *peEvOut);
void af_win_cap_worker_stop(dm_io af_win_pipe_st *pstP);
void af_win_cap_step(dm_io af_win_pipe_st *pstP, dm_in uint32 u32WaitMs,
                     dm_out af_win_cap_step_res_st *pstRes);
bool_t af_win_cap_worker_last_tiny_dirty(dm_in const af_win_cap_worker_st *pstW);
bool_t af_win_cap_dirty_is_tiny(dm_in const RECT *pastRects, dm_in uint32 u32Cnt,
                                dm_in uint32 u32SrcW, dm_in uint32 u32SrcH);
void af_win_cap_worker_set_cursor_draw(dm_io af_win_cap_worker_st *pstW, dm_in bool_t bDraw,
                                       dm_in bool_t bForceRedraw);
uint32 af_win_stream_retry_delay_ms(dm_in uint32 u32FailStreak);
void af_win_stream_on_worker_restarted(dm_io af_win_pipe_st *pstP, dm_in bool_t bDeskChg,
                                       dm_in uint64 u64NowUs);
bool_t af_win_stream_backoff_wait(dm_in HANDLE hStopEv, dm_in uint32 u32Ms);
void af_win_stream_commit_encode_res(dm_io bool_t *pbDirty, dm_io _Atomic bool_t *pbForceIdr,
                                     dm_in bool_t bSentKey, dm_in int iSubmitRc);
bool_t af_win_stream_should_keep_sharp(dm_in const af_win_pipe_st *pstP, dm_in bool_t bWantIdr,
                                       dm_in bool_t bTinyDirty);
void af_win_stream_on_encode_pace(dm_io af_win_pipe_st *pstP, dm_in bool_t bKeepSharp,
                                  dm_in bool_t bTinyDirty, dm_in bool_t bWantIdr,
                                  dm_in uint64 u64NowUs);
af_win_sharp_trigger_et af_win_stream_eval_sharp_trigger(dm_in const af_win_pipe_st *pstP,
                                                         dm_in uint64 u64NowUs,
                                                         dm_in bool_t bCurTinyDirty);
void af_win_stream_commit_sharp_ex(dm_io af_win_pipe_st *pstP, dm_in int iIdleRc,
                                   dm_in bool_t bBounded, dm_in uint64 u64NowUs);
void af_win_stream_commit_idle_sharp(dm_io af_win_pipe_st *pstP, dm_in int iIdleRc);
void af_win_stream_diag_note_desk_sw_start(dm_io af_win_pipe_st *pstP, dm_in uint64 u64NowUs);
void af_win_stream_diag_on_desk_recovery(dm_io af_win_pipe_st *pstP, dm_in uint32 u32Retries,
                                         dm_in int iFlushRc, dm_in uint64 u64FlushMs);
void af_win_stream_diag_harvest_mf(dm_io af_win_pipe_st *pstP);
void af_win_stream_diag_snapshot(dm_in const af_win_pipe_st *pstP,
                                 dm_out af_win_stream_diag_snap_st *pstOut);
void af_win_stream_diag_log_stop(dm_in const af_win_pipe_st *pstP);
bool_t af_win_stream_host_cur_visible(void);
bool_t af_win_stream_eval_cursor_step(dm_io af_win_pipe_st *pstP, dm_in int32 i32CurX,
                                      dm_in int32 i32CurY, dm_in uint64 u64NowNs,
                                      dm_out uint32 *pu32CurFlags);
bool_t af_win_stream_poll_cursor_now(dm_io af_win_pipe_st *pstP);

/* AF-016 Windows 音频格式转换、重采样、分帧与 QPC 时钟对齐（均 <= 5 参） */
#define AF_WIN_AUD_MAX_FRAME 960u
#define AF_WIN_AUD_OUT_CH    2u

typedef enum af_win_aud_sample_fmt
{
  AF_WIN_AUD_FMT_S16 = 0,
  AF_WIN_AUD_FMT_S24_3B = 1,
  AF_WIN_AUD_FMT_S24_IN_32 = 2,
  AF_WIN_AUD_FMT_S32 = 3,
  AF_WIN_AUD_FMT_F32 = 4
} af_win_aud_sample_fmt_et;

typedef struct af_win_aud_src_fmt
{
  uint32 u32SampleRate;
  uint16 u16Channels;
  uint16 u16BlockAlign;
  af_win_aud_sample_fmt_et eSampleFmt;
} af_win_aud_src_fmt_st;

typedef struct af_win_aud_pkt
{
  const void *pvData;
  uint32 u32SrcFrames;
  uint64 u64CaptureUs;
  bool_t bSilent;
  bool_t bDiscontinuity;
} af_win_aud_pkt_st;

typedef struct af_win_aud_conv
{
  af_win_aud_src_fmt_st stSrc;
  uint32 u32DstRate;
  uint16 u16FrameSamples;
  double dPhase;
  float fPrevL;
  float fPrevR;
  bool_t bHasPrev;
  int16 ai16Accum[AF_WIN_AUD_MAX_FRAME * AF_WIN_AUD_OUT_CH];
  uint32 u32AccumFrames;
  bool_t bAccumSilent;
  bool_t bPendingDiscont;
  uint64 u64AccumStartUs;
} af_win_aud_conv_st;

int af_win_aud_conv_init(dm_out af_win_aud_conv_st *pstConv,
                         dm_in const af_win_aud_src_fmt_st *pstSrc,
                         dm_in uint32 u32DstRate, dm_in uint16 u16FrameSamples);
void af_win_aud_conv_reset(dm_io af_win_aud_conv_st *pstConv, dm_in bool_t bMarkDiscont);
int af_win_aud_conv_push(dm_io af_win_aud_conv_st *pstConv,
                         dm_in const af_win_aud_pkt_st *pstPkt,
                         dm_in af_plat_aud_pcm_cb pfOnPcm, dm_io void *pvUser);
uint64 af_win_aud_align_qpc_us(dm_in uint64 u64QpcPos100ns, dm_in uint64 u64NowUs,
                               dm_in uint32 u32Frames, dm_in uint32 u32SrcRate,
                               dm_in bool_t bTsErr);
void af_win_aud_fill_wfx(dm_out void *pvWfx, dm_in uint32 u32Rate, dm_in bool_t bFloat,
                         dm_out af_win_aud_src_fmt_st *pstSrc);
bool_t af_win_aud_parse_wfx(dm_in const void *pvWfx, dm_out af_win_aud_src_fmt_st *pstSrc);
int af_win_audio_last_mode(void);

/* AF-013 V2 Windows AfarVDD 虚拟屏与 CCD 多屏排列内部协作接口（均 <= 5 参） */
typedef struct af_win_ccd_plan
{
  DISPLAYCONFIG_PATH_INFO *pastPaths;
  uint32 u32PathCnt;
  DISPLAYCONFIG_MODE_INFO *pastModes;
  uint32 *pu32ModeCnt;
  uint32 u32ModeCap;
} af_win_ccd_plan_st;

uint32 af_win_disp_id_from_target(dm_in LUID stLuid, dm_in uint32 u32TargetId);
bool_t af_win_disp_find_by_target(dm_in LUID stLuid, dm_in uint32 u32TargetId,
                                  dm_out uint32 *pu32DispIdOut);
void af_win_disp_force_refresh(void);
bool_t af_win_vdd_is_virtual_target(dm_in LUID stLuid, dm_in uint32 u32TargetId);
int af_win_vdd_build_add_req(dm_in uint32 u32Serial, dm_in uint32 u32MaxPw,
                             dm_in const af_vd_mode_req_st *pastModes, dm_in uint32 u32Count,
                             dm_out void *pvReqOut);
int af_win_ccd_transform_layout(dm_io af_win_ccd_plan_st *pstPlan,
                                dm_in const af_plat_disp_origin_st *pastItems,
                                dm_in uint32 u32ItemCnt);
void af_win_vdd_set_pipe_name_for_test(dm_in const wchar_t *pwcPipeName);
void af_win_vdd_reset_cache_for_test(void);

/* AF-040/043 Windows 原生多点触控透传测试钩子与状态管理（均 <= 5 参） */
typedef BOOL (*af_win_touch_inject_hook_fn)(dm_in const POINTER_TYPE_INFO *pstInfo,
                                            dm_in UINT32 u32Cnt);
typedef bool_t (*af_win_touch_avail_hook_fn)(void);
typedef bool_t (*af_win_touch_desk_hook_fn)(void);
void af_win_touch_set_inject_hook(dm_in af_win_touch_inject_hook_fn pfHook);
void af_win_touch_set_avail_hook(dm_in af_win_touch_avail_hook_fn pfHook);
void af_win_touch_set_desk_hook(dm_in af_win_touch_desk_hook_fn pfHook);
void af_win_touch_set_vdesk_origin_override(dm_in bool_t bEnable, dm_in LONG lOriginX,
                                            dm_in LONG lOriginY);
void af_win_touch_heartbeat_tick_for_test(void);
void af_win_touch_reset_state(void);
uint32 af_win_touch_active_count(void);
void af_win_touch_diag_get(dm_out af_plat_input_diag_st *pstOut);

/* AF-064 / AF-091 Windows 剪贴板 PNG 内存解码为 24bpp BI_RGB CF_DIB（均 <= 5 参） */
int af_win_clip_png_to_dib(dm_in const uint8 *pu8Png, dm_in uint32 u32Len,
                           dm_out uint8 **ppu8Dib, dm_out uint32 *pu32DibLen);

#ifdef __cplusplus
}
#endif

#endif /* AF_WIN_INT_H */
