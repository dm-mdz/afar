/**
 * @file    af_vw_lin_internal.h
 * @brief   Afar Linux 控端（GTK4/WebKitGTK 6.0/NVDEC/libavcodec/PipeWire/libsecret）内部共享契约。
 *          SPDX-License-Identifier: Apache-2.0
 */
#ifndef AF_VW_LIN_INTERNAL_H
#define AF_VW_LIN_INTERNAL_H

#include "af_modules.h"
#include "af_viewer_plat.h"
#include "base/af_json.h"

#include <dm/diag.h>
#include <dm/log.h>
#include <dm/mem.h>
#include <dm/type.h>

#include <cairo.h>
#include <gio/gio.h>
#include <gtk/gtk.h>
#include <libsecret/secret.h>
#include <webkit/webkit.h>

#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define AF_VW_LIN_PATH_MAX    512u
#define AF_VW_LIN_HIT_MAX     32u
#define AF_VW_LIN_REQ_MAP_MAX 64u
#define AF_VW_LIN_HUD_Q_MAX   8u
#define AF_VW_LIN_MIC_MAX     32u

typedef struct af_vw_lin_req_slot
{
  uint64 u64ReqId;
  bool_t bFromHud;
  bool_t bUsed;
} af_vw_lin_req_slot_st;

typedef struct af_vw_lin_hud_q
{
  char *apcItems[AF_VW_LIN_HUD_Q_MAX];
  uint32 u32Head;
  uint32 u32Cnt;
} af_vw_lin_hud_q_st;

typedef struct af_vw_lin_rect_f
{
  float fX;
  float fY;
  float fW;
  float fH;
} af_vw_lin_rect_f_st;

typedef struct af_vw_lin_mic_sel
{
  uint32 au32PhysIds[AF_VW_LIN_MIC_MAX];
  uint32 u32PhysCnt;
  uint32 au32VirtIds[AF_VW_LIN_MIC_MAX];
  uint32 u32VirtCnt;
  uint32 u32SelectedPhysId;
} af_vw_lin_mic_sel_st;

/* ---- 最小 CUDA / NVDEC 与 libavcodec 运行期 ABI（Apache-2.0，零专有头依赖） ---- */

typedef int af_cu_res_t;
typedef uintptr_t af_cu_devptr_t;

typedef struct af_vw_cu_memcpy2d
{
  size_t srcXInBytes;
  size_t srcY;
  int srcMemoryType;
  const void *srcHost;
  af_cu_devptr_t srcDevice;
  void *srcArray;
  size_t srcPitch;
  size_t dstXInBytes;
  size_t dstY;
  int dstMemoryType;
  void *dstHost;
  af_cu_devptr_t dstDevice;
  void *dstArray;
  size_t dstPitch;
  size_t WidthInBytes;
  size_t Height;
} af_vw_cu_memcpy2d_st;

typedef struct af_vw_cuvid_caps
{
  int eCodecType;
  int eChromaFormat;
  unsigned int nBitDepthMinus8;
  unsigned int reserved1[3];
  unsigned char bIsSupported;
  unsigned char nNumNVDECs;
  unsigned short nOutputFormatMask;
  unsigned int nMaxWidth;
  unsigned int nMaxHeight;
  unsigned int nMaxMBCount;
  unsigned short nMinWidth;
  unsigned short nMinHeight;
  unsigned char bIsHistogramSupported;
  unsigned char nCounterBitDepth;
  unsigned short nMaxHistogramBins;
  unsigned int reserved3[10];
} af_vw_cuvid_caps_st;

typedef struct af_vw_cuvid_fmt
{
  int codec;
  unsigned int fpsNum;
  unsigned int fpsDen;
  unsigned char progSeq;
  unsigned char lumaDepthM8;
  unsigned char chromaDepthM8;
  unsigned char minSurfs;
  unsigned int codedW;
  unsigned int codedH;
  int dispL;
  int dispT;
  int dispR;
  int dispB;
  int chromaFormat;
  unsigned int bitrate;
  int darX;
  int darY;
  unsigned char vidSig[4];
  unsigned int seqHdrLen;
} af_vw_cuvid_fmt_st;

typedef struct af_vw_cuvid_disp_info
{
  int picIdx;
  int progFrame;
  int tff;
  int repeatFirst;
  long long ts;
} af_vw_cuvid_disp_info_st;

typedef struct af_vw_cuvid_create_info
{
  unsigned long ulWidth;
  unsigned long ulHeight;
  unsigned long ulNumDecodeSurfaces;
  int CodecType;
  int ChromaFormat;
  unsigned long ulCreationFlags;
  unsigned long bitDepthMinus8;
  unsigned long ulIntraDecodeOnly;
  unsigned long ulMaxWidth;
  unsigned long ulMaxHeight;
  unsigned long Reserved1;
  short dispArea[4];
  int OutputFormat;
  int DeinterlaceMode;
  unsigned long ulTargetWidth;
  unsigned long ulTargetHeight;
  unsigned long ulNumOutputSurfaces;
  void *vidLock;
  short targetRect[4];
  unsigned long enableHistogram;
  unsigned long Reserved2[4];
} af_vw_cuvid_create_info_st;

typedef struct af_vw_cuvid_parser_params
{
  int CodecType;
  unsigned int ulMaxNumDecodeSurfaces;
  unsigned int ulClockRate;
  unsigned int ulErrorThreshold;
  unsigned int ulMaxDisplayDelay;
  unsigned int uFlags;
  unsigned int uReserved1[4];
  void *pUserData;
  int (*pfnSeq)(void *, af_vw_cuvid_fmt_st *);
  int (*pfnDec)(void *, void *);
  int (*pfnDisp)(void *, af_vw_cuvid_disp_info_st *);
  int (*pfnOpPt)(void *, void *);
  int (*pfnSei)(void *, void *);
  void *pvReserved2[5];
  void *pExtVideoInfo;
} af_vw_cuvid_parser_params_st;

typedef struct af_vw_cuvid_pkt
{
  unsigned long flags;
  unsigned long payloadSize;
  const unsigned char *payload;
  long long ts;
} af_vw_cuvid_pkt_st;

typedef struct af_vw_cuvid_proc_params
{
  int progFrame;
  int secondField;
  int tff;
  int unpaired;
  unsigned int rFlags;
  unsigned int rZero;
  unsigned long long rawTs;
  unsigned int rawFps;
  unsigned int rawInputFmt;
  unsigned long long rawOutDptr;
  unsigned int rawOutPitch;
  unsigned int reserved1;
  void *outStream;
  unsigned int reserved[46];
  unsigned long long *histDptr;
  void *pvRes[1];
} af_vw_cuvid_proc_params_st;

#if defined(__x86_64__) || defined(__LP64__)
_Static_assert(sizeof(af_vw_cuvid_proc_params_st) == 264u, "CUVIDPROCPARAMS ABI size must be 264");
_Static_assert(offsetof(af_vw_cuvid_proc_params_st, outStream) == 56u, "outStream offset must be 56");
_Static_assert(offsetof(af_vw_cuvid_proc_params_st, histDptr) == 248u, "histDptr offset must be 248");
#endif

typedef struct af_vw_av_pkt_hdr
{
  void *pvBuf;
  int64 i64Pts;
  int64 i64Dts;
  uint8 *pu8Data;
  int iSize;
} af_vw_av_pkt_hdr_st;

typedef struct af_vw_av_frame_hdr
{
  uint8 *apu8Data[8];
  int aiLine[8];
} af_vw_av_frame_hdr_st;

typedef struct af_vw_nvdec_api
{
  void *pvCudaLib;
  void *pvCuvidLib;
  af_cu_res_t (*pfCuInit)(unsigned int);
  af_cu_res_t (*pfCuDevGet)(int *, int);
  af_cu_res_t (*pfCuCtxCreate)(void **, unsigned int, int);
  af_cu_res_t (*pfCuCtxDestroy)(void *);
  af_cu_res_t (*pfCuCtxPush)(void *);
  af_cu_res_t (*pfCuCtxPop)(void **);
  af_cu_res_t (*pfCuMemcpy2D)(const af_vw_cu_memcpy2d_st *);
  af_cu_res_t (*pfGetCaps)(af_vw_cuvid_caps_st *);
  af_cu_res_t (*pfCreateParser)(void **, af_vw_cuvid_parser_params_st *);
  af_cu_res_t (*pfDestroyParser)(void *);
  af_cu_res_t (*pfParseData)(void *, af_vw_cuvid_pkt_st *);
  af_cu_res_t (*pfCreateDec)(void **, af_vw_cuvid_create_info_st *);
  af_cu_res_t (*pfDestroyDec)(void *);
  af_cu_res_t (*pfDecPic)(void *, void *);
  af_cu_res_t (*pfMapFrame64)(void *, int, af_cu_devptr_t *, unsigned int *,
                              af_vw_cuvid_proc_params_st *);
  af_cu_res_t (*pfUnmapFrame64)(void *, af_cu_devptr_t);
  void *pvCuCtx;
  void *pvParser;
  void *pvDec;
  uint16 u16DecW;
  uint16 u16DecH;
  bool_t b420;
  bool_t b444;
  bool_t bLoaded;
} af_vw_nvdec_api_st;

typedef struct af_vw_avc_api
{
  void *pvAvcLib;
  void *pvAvuLib;
  const void *(*pfFindByName)(const char *);
  void *(*pfAllocCtx)(const void *);
  void (*pfFreeCtx)(void **);
  int (*pfOpen2)(void *, const void *, void **);
  int (*pfSendPkt)(void *, const void *);
  int (*pfRecvFrame)(void *, void *);
  void *(*pfPktAlloc)(void);
  void (*pfPktFree)(void **);
  int (*pfNewPkt)(void *, int);
  void (*pfPktUnref)(void *);
  void *(*pfFrameAlloc)(void);
  void (*pfFrameFree)(void **);
  void (*pfFrameUnref)(void *);
  void *pvCtx;
  void *pvPkt;
  void *pvFrame;
  bool_t bLoaded;
} af_vw_avc_api_st;

typedef struct af_vw_lin_ctx
{
  af_vw_app_cfg_st stCfg;
  char acUiDir[AF_VW_LIN_PATH_MAX];
  char acDataDir[AF_VW_LIN_PATH_MAX];
  char acDeviceName[65];

  GtkApplication *pApp;
  bool_t bGtkReady;
  bool_t bSchemeRegistered;
  bool_t bAppHeld;
  _Atomic bool_t bLoopRunning;
  _Atomic bool_t bQuitRequested;
  _Atomic bool_t bQuitNotified;

  GtkWindow *pConsoleWin;
  WebKitWebView *pConsoleView;
  bool_t bConsoleLoaded;
  _Atomic bool_t bConsoleOpen;

  GtkWindow *pStreamWin;
  GtkWidget *pOverlay;
  GtkWidget *pGlArea;
  GtkWidget *pHudPass;
  WebKitWebView *pHudView;
  bool_t bHudLoaded;
  _Atomic bool_t bStreamOpen;
  _Atomic bool_t bStreamFullscreen;
  _Atomic uint16 u16MaxFps;
  guint uIdleInhibitCookie;
  gulong uFullscreenSig;
  uint64 u64StreamGen;

  pthread_mutex_t stLock;
  bool_t bLockInit;
  af_vw_lin_req_slot_st astReqMap[AF_VW_LIN_REQ_MAP_MAX];
  af_vw_lin_hud_q_st stHudQueue;
} af_vw_lin_ctx_st;

/* ---- app 模块内部共享函数（af_vw_lin_app.c） ---- */
af_vw_lin_ctx_st *af_vw_lin_ctx(void);
WebKitWebView *af_vw_lin_create_webview(dm_in const char *pcUri, dm_in bool_t bTransparent,
                                        dm_in bool_t bIsHud);
void af_vw_lin_eval_js(dm_in const char *pcTarget, dm_in const char *pcJs);
void af_vw_lin_cmd_reply(dm_in uint64 u64ReqId, dm_in const char *pcJson);
void af_vw_lin_on_win_closed(dm_in bool_t bIsStream);
bool_t af_vw_lin_webview_ver(dm_out char *pcOut, dm_in size_t uCap);
void af_vw_lin_push_hud_banner(dm_in const char *pcText, dm_in uint32 u32DurationMs);
void af_vw_lin_hud_q_push(dm_io af_vw_lin_hud_q_st *pstQ, dm_io char *pcJsOwned);
char *af_vw_lin_hud_q_pop(dm_io af_vw_lin_hud_q_st *pstQ);
void af_vw_lin_hud_q_clear(dm_io af_vw_lin_hud_q_st *pstQ);

/* ---- gfx 模块内部共享函数（af_vw_lin_gfx.c） ---- */
int af_vw_lin_gfx_init(void);
void af_vw_lin_gfx_fini(void);
int af_vw_lin_gfx_open(dm_in uint64 u64Gen, dm_in const char *pcTitle, dm_in uint16 u16W,
                       dm_in uint16 u16H, dm_in bool_t bChroma444);
void af_vw_lin_gfx_close(dm_in uint64 u64Gen);
int af_vw_lin_gfx_submit(dm_in const af_cli_vid_frame_st *pstFrame);
void af_vw_lin_gfx_set_hit_rects(dm_in const af_vw_hit_rect_st *pastRects, dm_in uint32 u32Cnt);
void af_vw_lin_gfx_toggle_fullscreen(void);
bool_t af_vw_lin_gfx_is_fullscreen(void);
void af_vw_lin_gfx_probe(dm_out af_vw_codec_probe_st *pstOut);
cairo_region_t *af_vw_lin_gfx_build_region(dm_in const af_vw_hit_rect_st *pastRects,
                                           dm_in uint32 u32Cnt);
bool_t af_vw_lin_gfx_region_hit(dm_in const cairo_region_t *pReg, dm_in int32 i32X,
                                dm_in int32 i32Y);
void af_vw_lin_gfx_calc_letterbox(dm_in int32 i32WinW, dm_in int32 i32WinH, dm_in uint16 u16VidW,
                                  dm_in uint16 u16VidH, dm_out af_vw_lin_rect_f_st *pstOut);
bool_t af_vw_lin_gfx_get_content_rect(dm_out af_vw_lin_rect_f_st *pstOut);
void af_vw_lin_gfx_shader_sources(dm_out const char **ppcVs, dm_out const char **ppcFs);
size_t af_vw_lin_gfx_hvcc_to_annexb(dm_in const uint8 *pu8In, dm_in size_t uInLen,
                                    dm_out uint8 *pu8Out, dm_in size_t uOutCap);
size_t af_vw_lin_gfx_uv_stride(dm_in uint16 u16W);
bool_t af_vw_lin_gfx_pack_nv12(dm_in const af_vw_av_frame_hdr_st *pstF, dm_in uint16 u16W,
                               dm_in uint16 u16H, dm_out uint8 *pu8Y, dm_out uint8 *pu8Uv);

/* ---- gfx / dec 子模块内部桥接（af_vw_lin_gfx.c <-> af_vw_lin_gfx_dec.c） ---- */
void af_vw_lin_gfx_plane_swap(dm_io uint8 **ppu8Y, dm_io uint8 **ppu8Uv,
                              dm_io uint16 *pu16W, dm_io uint16 *pu16H);
void af_vw_lin_gfx_plane_reset(dm_in uint16 u16W, dm_in uint16 u16H, dm_in bool_t bSetSize);
void af_vw_lin_gfx_plane_set_size(dm_in uint16 u16W, dm_in uint16 u16H);
void af_vw_lin_gfx_update_cursor_flags(dm_in uint32 u32Flags);
void af_vw_lin_gfx_dec_init(void);
void af_vw_lin_gfx_dec_fini(void);
int af_vw_lin_gfx_dec_open(dm_in uint64 u64Gen, dm_in uint16 u16W, dm_in uint16 u16H,
                           dm_in bool_t bChroma444);
void af_vw_lin_gfx_dec_close(dm_in uint64 u64Gen);
bool_t af_vw_lin_gfx_dec_gen_valid(dm_in uint64 u64Gen);

/* ---- input 模块内部共享函数（af_vw_lin_input.c） ---- */
int af_vw_lin_input_init(void);
void af_vw_lin_input_fini(void);
void af_vw_lin_input_attach_stream(dm_io GtkWindow *pWin, dm_io GtkWidget *pVideoWidget);
void af_vw_lin_input_detach_stream(void);
void af_vw_lin_input_set_inhibit(dm_in bool_t bEnable);
void af_vw_lin_input_request_paste_local(void);
uint16 af_vw_lin_evdev_to_hid(dm_in uint32 u32Evdev);
uint16 af_vw_lin_keysym_to_hid(dm_in uint32 u32Keysym);
uint16 af_vw_lin_key_to_hid(dm_in uint32 u32XkbKeycode, dm_in uint32 u32Keysym);
bool_t af_vw_lin_is_escape_combo(dm_in uint8 u8ModMask, dm_in uint16 u16Hid, dm_in bool_t bDown);
bool_t af_vw_lin_is_fullscreen_combo(dm_in uint8 u8ModMask, dm_in uint16 u16Hid, dm_in bool_t bDown);
void af_vw_lin_norm_content_pt(dm_in double dX, dm_in double dY,
                               dm_in const af_vw_lin_rect_f_st *pstRect, dm_out float *pfNx,
                               dm_out float *pfNy);

/* ---- media 模块内部共享函数（af_vw_lin_media.c） ---- */
int af_vw_lin_media_init(void);
void af_vw_lin_media_fini(void);
int af_vw_lin_secret_map_gerror(dm_in const GError *pErr);
int af_vw_lin_secret_set(dm_in const char *pcKey, dm_in const char *pcVal);
int af_vw_lin_secret_get(dm_in const char *pcKey, dm_out char *pcBuf, dm_in size_t uCap);
int af_vw_lin_secret_del(dm_in const char *pcKey);
int af_vw_lin_mdns_browse(dm_in uint32 u32TimeoutMs, dm_out af_cli_mdns_item_st *pastOut,
                          dm_in uint32 u32Cap, dm_out uint32 *pu32Count);
void af_vw_lin_probe_caps(dm_out af_cli_caps_st *pstCaps);
int af_vw_lin_biometric_auth(dm_in const char *pcReason, dm_out char *pcErrCode, dm_in size_t uCap);
int af_vw_lin_audio_play(dm_in const af_cli_aud_pcm_st *pstPcm);
int af_vw_lin_audio_mic_ctrl(dm_in bool_t bEnable, dm_in bool_t bLoopbackGuard);
bool_t af_vw_lin_battery_probe_dir(dm_in const char *pcSysPowerDir, dm_out int32 *pi32Pct,
                                   dm_out bool_t *pbCharging);
bool_t af_vw_lin_mic_is_virtual(dm_in const char *pcName);
void af_vw_lin_mic_sel_on_node(dm_io af_vw_lin_mic_sel_st *pstSel, dm_in uint32 u32Id,
                               dm_in const char *pcMediaClass, dm_in const char *pcName,
                               dm_in const char *pcDesc);
void af_vw_lin_mic_sel_on_remove(dm_io af_vw_lin_mic_sel_st *pstSel, dm_in uint32 u32Id);
bool_t af_vw_lin_mic_sel_resolve(dm_in const af_vw_lin_mic_sel_st *pstSel,
                                 dm_in bool_t bLoopbackGuard, dm_out uint32 *pu32TargetId,
                                 dm_out bool_t *pbBlocked);

#ifdef __cplusplus
}
#endif

#endif /* AF_VW_LIN_INTERNAL_H */
