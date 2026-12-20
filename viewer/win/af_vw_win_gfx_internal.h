/**
 * @file    af_vw_win_gfx_internal.h
 * @brief   Windows 控端图形解码渲染子模块（D3D11/MF/DComp/HUD）内部共享契约。
 *          SPDX-License-Identifier: Apache-2.0
 */
#ifndef AF_VW_WIN_GFX_INTERNAL_H
#define AF_VW_WIN_GFX_INTERNAL_H

#include "af_vw_win_internal.h"
#include <dm/diag.h>

#include <codecapi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <oleauto.h>
#include <strmif.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define AF_VW_STRM_CLASS     L"AfarViewerStreamWnd"
#define AF_VW_HUD_URL        L"https://afar.local/hud.html"
#define AF_VW_PS_CACHE_MAX   4096u
#define AF_VW_DEC_Q_CAP      8u
#define AF_VW_DEC_JOIN_MS    2000u
#define AF_VW_DEC_WAIT_MS    50u
#define AF_VW_STREAM_CHG_MAX 4u
#define AF_VW_SYNC_DRAIN_MAX 16u
#define AF_VW_IDR_REQ_WIN_NS 500000000ULL
#define AF_VW_GCS_RESULTSTR  0x0800u

/* ---- 1. 纯 C11 DirectComposition COM 声明（规避 Windows SDK dcomp.h C++ 重载） ---- */

typedef struct IAfDcompVisual IAfDcompVisual;
typedef struct IAfDcompTarget IAfDcompTarget;
typedef struct IAfDcompDev IAfDcompDev;

typedef struct IAfDcompVisualVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(IAfDcompVisual *pT, REFIID r, void **pp);
  ULONG(STDMETHODCALLTYPE *AddRef)(IAfDcompVisual *pT);
  ULONG(STDMETHODCALLTYPE *Release)(IAfDcompVisual *pT);
  void *apvSlot3to14[12];
  HRESULT(STDMETHODCALLTYPE *SetContent)(IAfDcompVisual *pT, IUnknown *pContent);
  HRESULT(STDMETHODCALLTYPE *AddVisual)(IAfDcompVisual *pT, IAfDcompVisual *pV, BOOL bAbove, IAfDcompVisual *pRef);
  HRESULT(STDMETHODCALLTYPE *RemoveVisual)(IAfDcompVisual *pT, IAfDcompVisual *pV);
  HRESULT(STDMETHODCALLTYPE *RemoveAllVisuals)(IAfDcompVisual *pT);
  void *pvSetCompositeMode;
} IAfDcompVisualVtbl;
struct IAfDcompVisual { const IAfDcompVisualVtbl *lpVtbl; };

typedef struct IAfDcompTargetVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(IAfDcompTarget *pT, REFIID r, void **pp);
  ULONG(STDMETHODCALLTYPE *AddRef)(IAfDcompTarget *pT);
  ULONG(STDMETHODCALLTYPE *Release)(IAfDcompTarget *pT);
  HRESULT(STDMETHODCALLTYPE *SetRoot)(IAfDcompTarget *pT, IAfDcompVisual *pVisual);
} IAfDcompTargetVtbl;
struct IAfDcompTarget { const IAfDcompTargetVtbl *lpVtbl; };

typedef struct IAfDcompDevVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(IAfDcompDev *pT, REFIID r, void **pp);
  ULONG(STDMETHODCALLTYPE *AddRef)(IAfDcompDev *pT);
  ULONG(STDMETHODCALLTYPE *Release)(IAfDcompDev *pT);
  HRESULT(STDMETHODCALLTYPE *Commit)(IAfDcompDev *pT);
  HRESULT(STDMETHODCALLTYPE *WaitForCommitCompletion)(IAfDcompDev *pT);
  void *pvGetFrameStatistics;
  HRESULT(STDMETHODCALLTYPE *CreateTargetForHwnd)(IAfDcompDev *pT, HWND hWnd, BOOL bTop, IAfDcompTarget **ppOut);
  HRESULT(STDMETHODCALLTYPE *CreateVisual)(IAfDcompDev *pT, IAfDcompVisual **ppOut);
} IAfDcompDevVtbl;
struct IAfDcompDev { const IAfDcompDevVtbl *lpVtbl; };

/* ---- 2. 跨子文件共享结构体与 GUID ---- */

extern const GUID kAfGfxIidD3d11VidDev;
extern const GUID kAfGfxIidWv2Ctrl;
extern const GUID kAfGfxIidWv2CompDone;
extern const GUID kAfGfxMfSubY410;

typedef struct af_vw_dec_async_cb {
  const IMFAsyncCallbackVtbl *lpVtbl;
  _Atomic LONG lRef;
  _Atomic uint32 a32NeedInput;
  _Atomic uint32 a32HaveOutput;
  _Atomic bool_t abFatal;
  _Atomic bool_t abClosing;
  HANDLE hWakeDup;
} af_vw_dec_async_cb_st;

typedef struct af_vw_vid_q_item {
  uint8 *pu8Data;
  uint32 u32Len;
  uint32 u32Flags;
  uint64 u64CaptureUs;
  uint16 u16W;
  uint16 u16H;
} af_vw_vid_q_item_st;

typedef struct af_vw_dec_rt {
  uint64 u64Gen;
  uint16 u16SrcW;
  uint16 u16SrcH;
  uint32 u32CodedW;
  uint32 u32CodedH;
  uint32 u32CurWinW;
  uint32 u32CurWinH;
  uint32 u32VpInW;
  uint32 u32VpInH;
  uint32 u32VpOutW;
  uint32 u32VpOutH;
  uint32 u32CpuTexW;
  uint32 u32CpuTexH;
  DXGI_FORMAT eCpuTexFmt;
  UINT32 u32OutCbSize;
  UINT32 u32OutStride;
  GUID stOutSub;
  UINT32 u32SpsNomRange;
  UINT32 u32MfNomRange;
  UINT32 u32VpNomRange;
  bool_t bSpsHasMatrix;
  bool_t bSpsMatrixBt601;
  bool_t bMfHasMatrix;
  bool_t bMfMatrixBt601;
  bool_t bVpMatrixBt601;
  bool_t bWant444;
  bool_t bReported444Fail;
  bool_t bIsAsync;
  bool_t bD3dBound;
  bool_t bMftAllocOut;
  bool_t bHasConfig;
  bool_t bHasKeyframe;
  bool_t bSentPsOnce;
  bool_t bLoggedConfig;
  bool_t bLoggedStreamChg;
  bool_t bFirstPresented;
  IMFDXGIDeviceManager *pDxgiMgr;
  UINT uResetTok;
  IMFTransform *pDec;
  IMFMediaEventGenerator *pEvtGen;
  af_vw_dec_async_cb_st *pstAsyncCb;
  ID3D11VideoProcessorEnumerator *pVpEnum;
  ID3D11VideoProcessor *pVp;
  ID3D11Texture2D *pCpuTex;
  ID3D11Texture2D *pLastTex;
  uint32 u32LastTexW;
  uint32 u32LastTexH;
  DXGI_FORMAT eLastTexFmt;
  bool_t bHasLastFrame;
  uint32 u32PsLen;
  uint8 au8PsAnnexB[AF_VW_PS_CACHE_MAX];
  dm_diag_u64_st stWarnDecNs;
  dm_diag_u64_st stIdrReqNs;
  uint64 u64DecErrCnt;
} af_vw_dec_rt_st;

typedef struct af_vw_win_gfx_ctx {
  /* 仅保护 8 槽有界帧队列与唤醒句柄，绝不嵌套 COM/D3D/UI 调用（<50us 叶子锁） */
  SRWLOCK stQLock;
  SRWLOCK stHitLock;

  /* 原子热路径状态：UI / 收包 / 解码三线程无锁协同 */
  _Atomic bool_t abAccepting;
  _Atomic bool_t abStopDec;
  _Atomic bool_t abResizeDirty;
  _Atomic uint64 a64ActiveGen;
  _Atomic uint32 a32TargetWinW;
  _Atomic uint32 a32TargetWinH;
  _Atomic uint32 a32SrcW;
  _Atomic uint32 a32SrcH;
  _Atomic uint32 a32LastPrebufKept;
  _Atomic bool_t abRemoteCursorBaked;

  /* 受 stQLock 保护的有界帧队列 */
  bool_t bQAccept;
  uint64 u64QGen;
  HANDLE hWakeEv;
  af_vw_vid_q_item_st astQ[AF_VW_DEC_Q_CAP];
  uint32 u32QCnt;

  /* UI 线程专属状态（仅在 UI 线程读写，解码线程启动前写入、退出后释放） */
  bool_t bClassReg;
  bool_t bStreamOpen;
  bool_t bWant444;
  bool_t bFullscreen;
  bool_t bSleepInhibited;
  bool_t bHasSavedPlace;
  DWORD dwSavedStyle;
  DWORD dwSavedExStyle;
  WINDOWPLACEMENT stSavedPlace;
  ULONGLONG u64LastFsToggleMs;
  uint64 u64UiGen;
  uint16 u16InitSrcW;
  uint16 u16InitSrcH;
  uint32 u32InitWinW;
  uint32 u32InitWinH;
  HWND hStreamWnd;
  HANDLE hDecThread;

  /* D3D11/DXGI：UI 线程创建并交由解码线程独占渲染；解码线程退出后由 UI 线程释放 */
  ID3D11Device *pDev;
  ID3D11DeviceContext *pCtx;
  ID3D11VideoDevice *pVidDev;
  ID3D11VideoContext *pVidCtx;
  IDXGISwapChain1 *pSwap;

  /* DirectComposition & HUD WebView2：全程仅 UI 线程访问 */
  IAfDcompDev *pDcomp;
  IAfDcompTarget *pTarget;
  IAfDcompVisual *pRootVis;
  IAfDcompVisual *pVidVis;
  IAfDcompVisual *pHudVis;
  IAfWv2CompCtrl *pHudComp;
  IAfWv2Ctrl *pHudCtrl;

  /* 受 stHitLock 保护的 HUD 命中矩形 */
  uint32 u32HitCnt;
  af_vw_hit_rect_st astHitRects[AF_VW_WIN_HIT_RECT_MAX];
} af_vw_win_gfx_ctx_st;

/* ---- 3. 跨子文件内部函数声明（全带 dm_in/dm_out/dm_io，参数 <= 5） ---- */

/* af_vw_win_gfx.c */
af_vw_win_gfx_ctx_st *af_vw_win_gfx_ctx(void);
void af_vw_win_gfx_signal_wake(void);

/* af_vw_win_gfx_hud.c */
void af_vw_win_gfx_calc_content_rect(dm_in uint32 u32Ww, dm_in uint32 u32Wh, dm_in uint32 u32Sw,
                                     dm_in uint32 u32Sh, dm_out af_cli_hit_rect_st *pstRect);
void af_vw_win_gfx_update_remote_cursor_flag(dm_in uint32 u32Flags);
LRESULT CALLBACK af_vw_win_gfx_stream_wnd_proc(dm_in HWND hWnd, dm_in UINT uMsg,
                                               dm_in WPARAM wParam, dm_in LPARAM lParam);
void af_vw_win_gfx_calc_initial_rect(dm_in uint16 u16SrcW, dm_in uint16 u16SrcH, dm_out RECT *pstOut);

/* af_vw_win_gfx_d3d.c */
void af_vw_win_gfx_rel(dm_io void **ppObj);
const char *af_vw_win_gfx_sub_name(dm_in const GUID *pSub);
const char *af_vw_win_gfx_nom_range_name(dm_in UINT32 u32Nom);
bool_t af_vw_win_gfx_vp_supports_in_fmt(dm_io ID3D11VideoDevice *pVidDev, dm_in DXGI_FORMAT eFmt);
bool_t af_vw_win_gfx_init_d3d_dcomp(dm_in HWND hWnd, dm_in uint32 u32W, dm_in uint32 u32H);
void af_vw_win_gfx_release_d3d_dcomp_on_ui(void);
void af_vw_win_gfx_dec_warn_hr(dm_io af_vw_dec_rt_st *pstRt, dm_in const char *pcStep, dm_in HRESULT hr);
void af_vw_win_gfx_dec_report_444_fallback(dm_io af_vw_dec_rt_st *pstRt, dm_in const char *pcStep,
                                           dm_in HRESULT hr);
void af_vw_win_gfx_dec_resolve_cs(dm_in const af_vw_dec_rt_st *pstRt, dm_out UINT32 *pu32NomRange,
                                  dm_out bool_t *pbBt601);
bool_t af_vw_win_gfx_parse_sps_vui(dm_in const uint8 *pu8Sps, dm_in uint32 u32Len,
                                   dm_out UINT32 *pu32NomRange, dm_out bool_t *pbHasMatrix,
                                   dm_out bool_t *pbBt601);
void af_vw_win_gfx_dec_apply_resize_if_dirty(dm_io af_vw_dec_rt_st *pstRt);
void af_vw_win_gfx_dec_blit_and_present(dm_io af_vw_dec_rt_st *pstRt, dm_io ID3D11Texture2D *pTex,
                                        dm_in UINT uSubIdx, dm_in const char *pcPath);
void af_vw_win_gfx_dec_present_sample(dm_io af_vw_dec_rt_st *pstRt, dm_io IMFSample *pSample);

/* af_vw_win_gfx_mft.c */
void af_vw_win_gfx_dec_open_mft(dm_io af_vw_dec_rt_st *pstRt);
void af_vw_win_gfx_dec_close_mft(dm_io af_vw_dec_rt_st *pstRt);
void af_vw_win_gfx_dec_drain_output(dm_io af_vw_dec_rt_st *pstRt, dm_in bool_t bSingleAsyncEvent);

#ifdef __cplusplus
}
#endif

#endif /* AF_VW_WIN_GFX_INTERNAL_H */
