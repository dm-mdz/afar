/**
 ******************************************************************************
 * @file    af_plat_stream_int.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   macOS 屏幕采集、音频桥接与 VideoToolbox 硬编内部共享契约（仅 src/plat/ 内使用）。
 ******************************************************************************
 */
#ifndef AF_PLAT_STREAM_INT_H
#define AF_PLAT_STREAM_INT_H

#include <dm.h>
#include <dm/diag.h>
#include "plat/af_plat.h"
#include <stdatomic.h>
#include "plat/af_objc_undef.h"

#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <VideoToolbox/VideoToolbox.h>

@class SCStreamConfiguration;

#define AF_PLAT_AVG_BITRATE 10000000u
#define AF_PLAT_MIN_BITRATE 3000000u
#define AF_PLAT_MAX_BITRATE 40000000u
#define AF_PLAT_PEAK_BYTES_PER_S 1875000u
#define AF_PLAT_REV_NONE (~(uint64)0ULL)
#define AF_PS_VT_FLAG_KEEP_SHARP 0x80000000u

typedef struct af__plat_stream_ctx
{
  af_plat_stream_cfg_st stCfg;
  VTCompressionSessionRef pVt;
  CVPixelBufferRef pLastBuf;
  bool_t bActive;
  bool_t bStopping;
  bool_t bEff444;
  bool_t bForceNextIdr;
  af_video_view_st stView;
  uint64 u64LastPtsUs;
} af__plat_stream_ctx_st;

typedef struct af__plat_stream_diag
{
  dm_diag_u64_st u64FramesCap;
  dm_diag_u64_st u64FramesEnc;
  dm_diag_u64_st u64FramesDrop;
  dm_diag_u64_st u64IdrReq;
  dm_diag_u64_st u64IdrOut;
  dm_diag_u64_st u64IdleSharp;
  dm_diag_u64_st u64KeepSharp;
  dm_diag_u64_st u64EncUsSum;
  _Atomic uint64 u64EncUsMax;
  dm_diag_u64_st u64SwitchCnt;
  dm_diag_u64_st u64ErrCnt;
  _Atomic uint32 u32EncW;
  _Atomic uint32 u32EncH;
  _Atomic bool_t bActive;
  _Atomic bool_t bChroma444;
} af__plat_stream_diag_st;

extern af__plat_stream_ctx_st g_stAfPs;
extern af__plat_stream_diag_st g_stAfPsDiag;
extern _Atomic uint64 g_u64PsGen;
extern _Atomic uint64 g_u64PsRev;
extern _Atomic uint64 g_u64PsFirstKeyRev;
dispatch_queue_t af__ps_queue(void);
bool_t af__ps_current(dm_in uint64 gen, dm_in uint64 revision);
void af__ps_on_sc_error(dm_in uint64 gen, dm_in uint64 revision, dm_in int reason);
void af__ps_audio_apply_enabled(dm_in bool_t bEnable);
void af__ps_apply_sc_cursor_on_q(dm_in bool_t bShowCursor);
void af__ps_cur_init_on_q(dm_in bool_t bNoCursor);
void af__ps_cur_arm_on_q(void);
void af__ps_cur_stop_on_q(void);
bool_t af__ps_cur_showing_host(void);

id af__pa_stream_output(void);
dispatch_queue_t af__pa_audio_queue(void);
void af__pa_on_stream_rebuilt(void);

void af__ps_vt_apply_bitrate(dm_in VTCompressionSessionRef pVt, dm_in uint32 u32AvgBps,
                             dm_in uint32 u32PeakBytes);
int af__ps_vt_create(dm_in const af_plat_stream_cfg_st *pstCfg, dm_out bool_t *pbEff444);
void af__ps_vt_encode_buf(dm_in CVPixelBufferRef pBuf, dm_in bool_t bForceKey,
                          dm_in uint32 u32ExtraFlags, dm_in uint64 u64CapUs);
void af__ps_vt_teardown_locked(void);
void af__ps_activity_begin(void);
void af__ps_activity_end(void);
void af__ps_diag_log_start(dm_in const af_plat_stream_cfg_st *pstCfg, dm_in bool_t bEff444,
                           dm_in int iErr);

SCStreamConfiguration *af__ps_make_sc_cfg(dm_in const af_plat_stream_cfg_st *pstCfg,
                                          dm_in const af_video_view_st *pstView,
                                          dm_in bool_t bEff444);
bool_t af__ps_dirty_is_tiny(dm_in CFArrayRef pRects, dm_in double dRefArea);
uint32 af__ps_idle_flags(dm_in bool_t bTiny, dm_in bool_t bForceKey, dm_out bool_t *pbArm);
uint32 af__ps_idle_on_frame(dm_in CMSampleBufferRef pSample, dm_in CVPixelBufferRef pBuf,
                            dm_in bool_t bForceKey);
void af__ps_idle_arm(void);
void af__ps_idle_cancel(void);

#endif /* AF_PLAT_STREAM_INT_H */
