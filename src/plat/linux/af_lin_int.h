/**
 ******************************************************************************
 * @file    af_lin_int.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Linux 平台层冻结内部共享契约（仅 src/plat/linux/ 内包含，绝不向外泄露系统头）。
 ******************************************************************************
 */
#ifndef AF_LIN_INT_H
#define AF_LIN_INT_H

#include <dm.h>
#include <dm/fs.h>
#include <dm/log.h>
#include <dm/mem.h>
#include "af_modules.h"
#include "base/af_diag.h"
#include "plat/af_plat.h"
#include "plat/af_plat_mic.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- 1. 全局常量 ---- */
#define AF_LIN_HEVC_PS_MAX     512u
#define AF_LIN_DEFAULT_BPS     AF_DEFAULT_BITRATE_BPS
#define AF_LIN_ENC_MAX_LONG_PX 3840u
#define AF_LIN_CLIP_PNG_MIN    24u
#define AF_LIN_CLIP_PNG_MAX    (10u * 1024u * 1024u)
#define AF_LIN_CLIP_DIM_MAX    16384u
#define AF_LIN_CLIP_PIX_MAX    (64ULL * 1024ULL * 1024ULL)
#define AF_LIN_VIRT_MIC_NODE   "afar_virtual_mic"
#define AF_LIN_APP_ID          "com.afar.agent"

/* ---- 2. Portal 联合会话与锁屏状态契约（af_lin_portal.c） ---- */
typedef enum af_lin_portal_src
{
  AF_LIN_PORTAL_SRC_MONITOR = 1u,
  AF_LIN_PORTAL_SRC_VIRTUAL = 4u
} af_lin_portal_src_et;

typedef struct af_lin_portal_info
{
  int iPwFd;
  uint32 u32PwNodeId;
  int iEisFd;
  uint32 u32SrcW;
  uint32 u32SrcH;
  bool_t bHasCursorMeta;
  bool_t bFallbackDbus;
} af_lin_portal_info_st;

typedef struct af_lin_wake_ops
{
  bool_t (*pfIsScreenLocked)(dm_io void *pvCtx);
  bool_t (*pfSaverIsActive)(dm_io void *pvCtx);
  void (*pfSimulateActivity)(dm_io void *pvCtx);
  bool_t (*pfDeactivateSaver)(dm_io void *pvCtx);
  void (*pfSleepMs)(dm_in uint32 u32Ms);
} af_lin_wake_ops_st;

bool_t af_lin_logind_is_screen_locked(dm_out bool_t *pbLocked);
bool_t af_lin_portal_is_screen_locked(void);
bool_t af_lin_wake_screensaver_exec(dm_in const af_lin_wake_ops_st *pstOps, dm_io void *pvCtx);
void af_lin_portal_wake_screensaver_if_unlocked(void);
bool_t af_lin_portal_is_available(void);
int af_lin_portal_session_open(dm_in uint32 u32SrcTypes, dm_in bool_t bNoCursor,
                               dm_out af_lin_portal_info_st *pstInfo);
void af_lin_portal_session_cancel(void);
void af_lin_portal_session_close(void);
bool_t af_lin_portal_get_info(dm_out af_lin_portal_info_st *pstInfo);
int af_lin_portal_notify_pointer_abs(dm_in uint32 u32NodeId, dm_in double dX, dm_in double dY);
int af_lin_portal_notify_pointer_btn(dm_in int32 i32Btn, dm_in uint32 u32State);
int af_lin_portal_notify_pointer_axis(dm_in double dDx, dm_in double dDy);
int af_lin_portal_notify_keycode(dm_in int32 i32Keycode, dm_in uint32 u32State);
int af_lin_portal_notify_keysym(dm_in int32 i32Keysym, dm_in uint32 u32State);
int af_lin_portal_token_load(dm_in const char *pcPath, dm_out char *pcOut, dm_in size_t uCap);
int af_lin_portal_token_save(dm_in const char *pcPath, dm_in const char *pcToken);
void af_lin_portal_token_clear(dm_in const char *pcPath);
bool_t af_lin_portal_needs_screencast(dm_in uint32 u32SrcTypes);
bool_t af_lin_portal_parse_start_for_test(dm_in const void *pvRes, dm_in uint32 u32SrcTypes,
                                          dm_out af_lin_portal_info_st *pstInfo);
uint32 af_lin_stream_portal_src(dm_in bool_t bIsVd);

/* ---- 3. 视频原始帧与 PipeWire 共享流交接契约（af_lin_vd.c / af_lin_pw_cap.c） ---- */
typedef enum af_lin_pix_fmt
{
  AF_LIN_PIX_BGRX = 0,
  AF_LIN_PIX_BGRA = 1,
  AF_LIN_PIX_RGBX = 2,
  AF_LIN_PIX_RGBA = 3,
  AF_LIN_PIX_NV12 = 4
} af_lin_pix_fmt_et;

typedef struct af_lin_cap_frame
{
  bool_t bIsDmabuf;
  int iDmaFd;
  uint32 u32DmaOffset;
  uint32 u32DrmFourcc;
  uint64 u64DrmModifier;
  const uint8 *pu8Data;
  uint32 u32Stride;
  uint32 u32W;
  uint32 u32H;
  af_lin_pix_fmt_et eFmt;
  uint64 u64CaptureUs;
  bool_t bCursorVisible;
  int32 i32CursorX;
  int32 i32CursorY;
} af_lin_cap_frame_st;

typedef void (*af_lin_cap_frame_cb)(dm_in const af_lin_cap_frame_st *pstFrame, dm_io void *pvUser);

#define AF_LIN_PW_CHUNK_CORRUPTED (1u << 0)

typedef struct af_lin_pw_chunk_in
{
  uint32 u32Offset;
  uint32 u32Size;
  uint32 u32MaxSize;
  int32 i32Stride;
  uint32 u32Flags;
  uint32 u32W;
  uint32 u32H;
  af_lin_pix_fmt_et eFmt;
  bool_t bIsDmabuf;
} af_lin_pw_chunk_in_st;

bool_t af_lin_pw_map_pix_fmt(dm_in uint32 u32SpaFmt, dm_out af_lin_pix_fmt_et *peFmt,
                             dm_out uint32 *pu32Fourcc, dm_out uint32 *pu32Bpp);
bool_t af_lin_pw_chunk_valid(dm_in const af_lin_pw_chunk_in_st *pstIn, dm_out uint32 *pu32Stride,
                             dm_out uint32 *pu32Avail);
bool_t af_lin_pw_spa_buf_valid(dm_in const void *pvSpaBuf, dm_in const void *pvVidFmt,
                               dm_in bool_t bRequireMapped, dm_out uint32 *pu32Stride,
                               dm_out uint32 *pu32Avail);

/* ---- 4. 显示器与虚拟屏内部协作接口（af_lin_disp.c / af_lin_disp_layout.c / af_lin_vd.c） ---- */
#define AF_LIN_SCALES_MAX 16u

typedef struct af_lin_mode_ent
{
  char acId[64];
  af_disp_mode_st stMode;
  double adScales[AF_LIN_SCALES_MAX];
  uint32 u32ScaleCnt;
} af_lin_mode_ent_st;

typedef struct af_lin_disp_ent
{
  af_disp_info_st stInfo;
  char acConnector[64];
  char acCurModeId[64];
  double dScale;
  uint32 u32Transform;
  int32 i32RawX;
  int32 i32RawY;
  bool_t bVirtual;
  af_lin_mode_ent_st astModes[AF_DISP_MODES_MAX];
  uint32 u32ModeCnt;
} af_lin_disp_ent_st;

typedef struct af_lin_lm_plan
{
  int32 i32X;
  int32 i32Y;
  uint32 u32W;
  uint32 u32H;
  double dScale;
  uint32 u32Transform;
  bool_t bPrimary;
  uint32 au32Idx[AF_DISP_MAX];
  uint32 u32MonCnt;
} af_lin_lm_plan_st;

typedef struct af_lin_lm_rect
{
  int32 i32X;
  int32 i32Y;
  uint32 u32W;
  uint32 u32H;
  bool_t bPrimary;
} af_lin_lm_rect_st;

typedef struct af_lin_phys_mode
{
  af_disp_mode_st stMode;
  double adScales[AF_LIN_SCALES_MAX];
  uint32 u32ScaleCnt;
  bool_t bCurrent;
} af_lin_phys_mode_st;

uint32 af_lin_disp_make_id(dm_in const char *pcConnector, dm_in const char *pcVendor,
                           dm_in const char *pcProduct, dm_in const char *pcSerial);
bool_t af_lin_disp_connector_for_id(dm_in uint32 u32DispId, dm_out char *pcOut, dm_in size_t uCap);
bool_t af_lin_disp_first_active_conn(dm_out char *pcOut, dm_in size_t uCap);
void af_lin_disp_force_refresh(void);
typedef int (*af_lin_disp_fetch_fn)(dm_out af_lin_disp_ent_st astOut[AF_DISP_MAX],
                                    dm_out uint32 *pu32Cnt, dm_out uint32 *pu32Ser,
                                    dm_out uint32 *pu32LMode);
void af_lin_disp_set_ops_for_test(dm_in af_lin_disp_fetch_fn pfFetch, dm_in bool_t bWatchActive);
bool_t af_lin_disp_is_virtual_connector(dm_in const char *pcConnector);
uint32 af_lin_disp_parse_state_var(dm_in const void *pvState,
                                   dm_out af_lin_disp_ent_st astOut[AF_DISP_MAX],
                                   dm_out uint32 *pu32Serial, dm_out uint32 *pu32LMode);
void af_lin_calc_enc_size(dm_in uint32 u32SrcW, dm_in uint32 u32SrcH, dm_out uint16 *pu16EncW,
                          dm_out uint16 *pu16EncH);
uint32 af_lin_disp_expand_modes(dm_in const af_lin_phys_mode_st *pastPhys, dm_in uint32 u32PhysCnt,
                                dm_in double dFallbackScale, dm_out af_disp_mode_st *pastOut,
                                dm_in uint32 u32Cap);
double af_lin_disp_snap_scale(dm_in const af_lin_disp_ent_st *pstE, dm_in const char *pcModeId,
                              dm_in double dWant);
bool_t af_lin_disp_pack_rects(dm_io af_lin_lm_rect_st *pastRects, dm_in uint32 u32Cnt);
uint32 af_lin_disp_build_lms(dm_in const af_lin_disp_ent_st *pastDisps, dm_in uint32 u32Cnt,
                             dm_in uint32 u32LMode, dm_out af_lin_lm_plan_st astLms[AF_DISP_MAX]);

bool_t af_lin_vd_is_virtual_id(dm_in uint32 u32DispId);
int af_lin_vd_attach_sink(dm_in uint32 u32DispId, dm_in af_lin_cap_frame_cb pfOnFrame,
                          dm_io void *pvUser);
void af_lin_vd_detach_sink(dm_in uint32 u32DispId);
bool_t af_lin_vd_get_size(dm_in uint32 u32DispId, dm_out uint32 *pu32W, dm_out uint32 *pu32H);
bool_t af_lin_vd_pick_target_mode(dm_in uint32 u32MaxPw, dm_in const af_vd_mode_req_st *pastModes,
                                  dm_in uint32 u32Count, dm_out af_disp_mode_st *pstWant);
int af_lin_vd_resize_for_disp(dm_in uint32 u32DispId, dm_in uint32 u32Pw, dm_in uint32 u32Ph);

/* ---- 5. 输入与原生 10 指触控内部协作接口（af_lin_inject.c / af_lin_touch.c） ---- */
int af_lin_inject_bind_eis(dm_in int iEisFd, dm_in uint32 u32PwNodeId, dm_in bool_t bFallbackDbus);
void af_lin_inject_unbind_eis(void);
void af_lin_inject_set_region(dm_in const af_rect_f_st *pstBounds);
void af_lin_inject_release_all(void);

int af_lin_touch_bind_device(dm_io void *pvEiTouchDev, dm_in const af_rect_f_st *pstRegion);
void af_lin_touch_unbind_device(void);
void af_lin_touch_release_all(void);
uint32 af_lin_touch_active_count(void);
void af_lin_touch_diag_get(dm_out uint64 *pu64Ev, dm_out uint64 *pu64Fail);

/* ---- 6. PipeWire 视频流抓屏接口（af_lin_pw_cap.c） ---- */
typedef struct af_lin_pw_cap af_lin_pw_cap_st;

typedef struct af_lin_pw_cap_cfg
{
  int iPwFd;
  uint32 u32NodeId;
  uint32 u32DispId;
  bool_t bUseVdSink;
  bool_t bNoCursor;
  af_lin_cap_frame_cb pfOnFrame;
  void *pvUser;
} af_lin_pw_cap_cfg_st;

int af_lin_pw_cap_open(dm_in const af_lin_pw_cap_cfg_st *pstCfg, dm_out af_lin_pw_cap_st **ppOut);
void af_lin_pw_cap_close(dm_io af_lin_pw_cap_st *pstCap);
bool_t af_lin_pw_cap_is_shm_fallback(dm_in const af_lin_pw_cap_st *pstCap);

/* ---- 7. 纯 C11 HEVC Annex-B -> HVCC 与 SPS 4:4:4 校验（af_lin_hevc_nalu.c） ---- */
typedef struct af_lin_hevc_ps_cache
{
  uint8 au8Vps[AF_LIN_HEVC_PS_MAX];
  uint16 u16VpsLen;
  uint8 au8Sps[AF_LIN_HEVC_PS_MAX];
  uint16 u16SpsLen;
  uint8 au8Pps[AF_LIN_HEVC_PS_MAX];
  uint16 u16PpsLen;
} af_lin_hevc_ps_cache_st;

typedef struct af_lin_hevc_conv_in
{
  const uint8 *pu8AnnexB;
  size_t uLen;
  uint16 u16EncW;
  uint16 u16EncH;
  bool_t bCleanPoint;
  bool_t bChroma444;
  uint32 u32ExtraFlags;
} af_lin_hevc_conv_in_st;

typedef struct af_lin_hevc_conv_out
{
  uint8 *pu8Config;
  uint32 u32ConfigLen;
  uint32 u32ConfigFlags;
  uint8 *pu8Hvcc;
  uint32 u32HvccLen;
  uint32 u32FrameFlags;
  bool_t bIsKey;
} af_lin_hevc_conv_out_st;

int af_lin_hevc_ps_feed_annexb(dm_io af_lin_hevc_ps_cache_st *pstPs, dm_in const uint8 *pu8Data,
                               dm_in size_t uLen);
int af_lin_hevc_convert_annexb(dm_io af_lin_hevc_ps_cache_st *pstPs,
                               dm_in const af_lin_hevc_conv_in_st *pstIn,
                               dm_out af_lin_hevc_conv_out_st *pstOut);
bool_t af_lin_hevc_sps_is_444(dm_in const uint8 *pu8AnnexB, dm_in uint32 u32Len);

/* ---- 8. 硬件 HEVC 编码器虚表与分派契约（af_lin_enc*.c） ---- */
typedef enum af_lin_enc_backend
{
  AF_LIN_ENC_NONE = 0,
  AF_LIN_ENC_NVENC = 1,
  AF_LIN_ENC_VAAPI = 2
} af_lin_enc_backend_et;

typedef struct af_lin_enc_cfg
{
  uint16 u16EncW;
  uint16 u16EncH;
  uint16 u16Fps;
  uint32 u32AvgBps;
  bool_t bTry444;
  bool_t bForce420;
} af_lin_enc_cfg_st;

typedef struct af_lin_enc_pkt
{
  uint8 *pu8AnnexB;
  uint32 u32Len;
  bool_t bIsKey;
  uint64 u64CaptureUs;
} af_lin_enc_pkt_st;

typedef struct af_lin_enc_ops
{
  const char *pcName;
  af_lin_enc_backend_et eBackend;
  bool_t (*pfProbe)(dm_out bool_t *pbSupport444);
  int (*pfOpen)(dm_in const af_lin_enc_cfg_st *pstCfg, dm_out void **ppCtx,
                dm_out bool_t *pbEff444);
  int (*pfEncode)(dm_io void *pvCtx, dm_in const af_lin_cap_frame_st *pstFrame,
                  dm_in bool_t bForceIdr, dm_out af_lin_enc_pkt_st *pstOut);
  int (*pfSetBitrate)(dm_io void *pvCtx, dm_in uint32 u32AvgBps);
  void (*pfClose)(dm_io void *pvCtx);
} af_lin_enc_ops_st;

typedef struct af_lin_enc
{
  const af_lin_enc_ops_st *pstOps;
  void *pvImpl;
  bool_t bEff444;
} af_lin_enc_st;

const af_lin_enc_ops_st *af_lin_enc_nvenc_ops(void);
const af_lin_enc_ops_st *af_lin_enc_vaapi_ops(void);
af_lin_enc_backend_et af_lin_enc_probe(dm_out bool_t *pbSupport444);
int af_lin_enc_open(dm_in const af_lin_enc_cfg_st *pstCfg, dm_out af_lin_enc_st **ppOut,
                    dm_out bool_t *pbEff444);
int af_lin_enc_encode(dm_io af_lin_enc_st *pstEnc, dm_in const af_lin_cap_frame_st *pstFrame,
                      dm_in bool_t bForceIdr, dm_out af_lin_enc_pkt_st *pstOut);
int af_lin_enc_set_bitrate(dm_io af_lin_enc_st *pstEnc, dm_in uint32 u32AvgBps);
void af_lin_enc_close(dm_io af_lin_enc_st *pstEnc);
void af_lin_enc_set_ops_for_test(dm_in const af_lin_enc_ops_st *pstOps);
int af_lin_enc_frame_to_nv12(dm_in const af_lin_cap_frame_st *pstFrm, dm_in uint16 u16W,
                             dm_in uint16 u16H, dm_out uint8 *pu8Dst);
int af_lin_enc_frame_to_yuv444(dm_in const af_lin_cap_frame_st *pstFrm, dm_in uint16 u16W,
                               dm_in uint16 u16H, dm_out uint8 *pu8Dst);

/* ---- 9. 公共 OS/PipeWire 工具、剪贴板 Portal/PNG 校验与音频辅助 ---- */
typedef struct af_lin_clip_portal_ops
{
  int (*pfSetSelection)(dm_in const char *pcSession, dm_in bool_t bMutter);
  int (*pfOpenWriteFd)(dm_in const char *pcSession, dm_in bool_t bMutter, dm_in uint32 u32Serial);
  void (*pfWriteDone)(dm_in const char *pcSession, dm_in bool_t bMutter, dm_in uint32 u32Serial,
                      dm_in bool_t bOk);
} af_lin_clip_portal_ops_st;

void af_lin_pw_init_once(void);
const char *af_lin_strcasestr(dm_in const char *pcHay, dm_in const char *pcNeedle);
bool_t af_lin_find_in_path(dm_in const char *pcCmd, dm_out char *pcOut, dm_in size_t uCap);
bool_t af_lin_png_hdr_valid(dm_in const uint8 *pu8Png, dm_in uint32 u32Len, dm_out uint32 *pu32W,
                            dm_out uint32 *pu32H);
bool_t af_lin_clip_portal_request(dm_io void *pvBus, dm_in const char *pcSessionHandle);
bool_t af_lin_clip_portal_attach(dm_io void *pvBus, dm_in const char *pcSessionHandle);
void af_lin_clip_portal_detach(void);
bool_t af_lin_clip_portal_is_attached(void);
void af_lin_clip_portal_set_ops_for_test(dm_in const af_lin_clip_portal_ops_st *pstOps,
                                         dm_in const char *pcSessionHandle, dm_in bool_t bMutter);
bool_t af_lin_clip_portal_dispatch_for_test(dm_in const char *pcSession, dm_in const char *pcMime,
                                            dm_in uint32 u32Serial);
bool_t af_lin_audio_pcm_is_silent(dm_in const int16 *pi16Pcm, dm_in uint32 u32Samples);
uint32 af_lin_mic_ring_avail_for_test(void);

#ifdef __cplusplus
}
#endif

#endif /* AF_LIN_INT_H */
