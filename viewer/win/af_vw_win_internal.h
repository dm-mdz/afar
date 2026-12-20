/**
 * @file    af_vw_win_internal.h
 * @brief   Windows 控端平台薄壳内部共享声明、纯 C11 WebView2 COM 契约与跨模块接口。
 *          SPDX-License-Identifier: Apache-2.0
 */
#ifndef AF_VW_WIN_INTERNAL_H
#define AF_VW_WIN_INTERNAL_H

#include "af_modules.h"
#include "af_viewer_plat.h"
#include <dm/log.h>
#include <dm/mem.h>

#include <d3d11.h>
#include <dxgi1_2.h>
#include <stdatomic.h>
#include <windows.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define WM_AF_VW_QUIT           (WM_APP + 1u)
#define WM_AF_VW_SHOW_CONSOLE   (WM_APP + 2u)
#define WM_AF_VW_STREAM_OPEN    (WM_APP + 3u)
#define WM_AF_VW_STREAM_CLOSE   (WM_APP + 4u)
#define WM_AF_VW_EVAL_JS        (WM_APP + 5u)
#define WM_AF_VW_CMD_REPLY      (WM_APP + 6u)
#define WM_AF_VW_HIT_RECTS      (WM_APP + 7u)
#define WM_AF_VW_HOTKEY_INHIBIT    (WM_APP + 8u)
#define WM_AF_VW_VIDEO_PRESENT     (WM_APP + 9u)
#define WM_AF_VW_TOGGLE_FULLSCREEN (WM_APP + 10u)
#define WM_AF_VW_PASTE_LOCAL       (WM_APP + 11u)
#define WM_AF_VW_CURSOR_UPDATE     (WM_APP + 12u)
#define WM_AF_VW_CONSOLE_READY     (WM_APP + 13u)

#define AF_VW_WIN_PATH_MAX         512u
#define AF_VW_WIN_HIT_RECT_MAX     32u
#define AF_VW_IDI_APP              101u
#define AF_VW_IDT_COLD_SHOW        1u
#define AF_VW_COLD_SHOW_TIMEOUT_MS 800u
#define AF_VW_TOP_RESIZE_PX        4

/* ---- 1. 最小纯 C11 WebView2 COM 接口声明（零第三方 SDK 头依赖，严格对齐 WebView2 1.0 ABI） ---- */

typedef struct af_wv2_color
{
  BYTE A;
  BYTE R;
  BYTE G;
  BYTE B;
} af_wv2_color_st;

typedef struct af_wv2_reg_token
{
  INT64 value;
} af_wv2_reg_token_st;

typedef struct IAfWv2Env IAfWv2Env;
typedef struct IAfWv2Env3 IAfWv2Env3;
typedef struct IAfWv2Ctrl IAfWv2Ctrl;
typedef struct IAfWv2Ctrl2 IAfWv2Ctrl2;
typedef struct IAfWv2CompCtrl IAfWv2CompCtrl;
typedef struct IAfWv2 IAfWv2;
typedef struct IAfWv2_3 IAfWv2_3;
typedef struct IAfWv2MsgArgs IAfWv2MsgArgs;
typedef struct IAfWv2EnvDone IAfWv2EnvDone;
typedef struct IAfWv2CtrlDone IAfWv2CtrlDone;
typedef struct IAfWv2CompDone IAfWv2CompDone;
typedef struct IAfWv2MsgHandler IAfWv2MsgHandler;

typedef struct IAfWv2EnvDoneVtbl
{
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(IAfWv2EnvDone *pThis, REFIID riid, void **ppv);
  ULONG(STDMETHODCALLTYPE *AddRef)(IAfWv2EnvDone *pThis);
  ULONG(STDMETHODCALLTYPE *Release)(IAfWv2EnvDone *pThis);
  HRESULT(STDMETHODCALLTYPE *Invoke)(IAfWv2EnvDone *pThis, HRESULT hrRes, IAfWv2Env *pEnv);
} IAfWv2EnvDoneVtbl;
struct IAfWv2EnvDone { const IAfWv2EnvDoneVtbl *lpVtbl; };

typedef struct IAfWv2CtrlDoneVtbl
{
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(IAfWv2CtrlDone *pThis, REFIID riid, void **ppv);
  ULONG(STDMETHODCALLTYPE *AddRef)(IAfWv2CtrlDone *pThis);
  ULONG(STDMETHODCALLTYPE *Release)(IAfWv2CtrlDone *pThis);
  HRESULT(STDMETHODCALLTYPE *Invoke)(IAfWv2CtrlDone *pThis, HRESULT hrRes, IAfWv2Ctrl *pCtrl);
} IAfWv2CtrlDoneVtbl;
struct IAfWv2CtrlDone { const IAfWv2CtrlDoneVtbl *lpVtbl; };

typedef struct IAfWv2CompDoneVtbl
{
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(IAfWv2CompDone *pThis, REFIID riid, void **ppv);
  ULONG(STDMETHODCALLTYPE *AddRef)(IAfWv2CompDone *pThis);
  ULONG(STDMETHODCALLTYPE *Release)(IAfWv2CompDone *pThis);
  HRESULT(STDMETHODCALLTYPE *Invoke)(IAfWv2CompDone *pThis, HRESULT hrRes, IAfWv2CompCtrl *pComp);
} IAfWv2CompDoneVtbl;
struct IAfWv2CompDone { const IAfWv2CompDoneVtbl *lpVtbl; };

typedef struct IAfWv2MsgArgsVtbl
{
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(IAfWv2MsgArgs *pThis, REFIID riid, void **ppv);
  ULONG(STDMETHODCALLTYPE *AddRef)(IAfWv2MsgArgs *pThis);
  ULONG(STDMETHODCALLTYPE *Release)(IAfWv2MsgArgs *pThis);
  HRESULT(STDMETHODCALLTYPE *get_Source)(IAfWv2MsgArgs *pThis, LPWSTR *ppwcSource);
  HRESULT(STDMETHODCALLTYPE *get_WebMessageAsJson)(IAfWv2MsgArgs *pThis, LPWSTR *ppwcJson);
  HRESULT(STDMETHODCALLTYPE *TryGetWebMessageAsString)(IAfWv2MsgArgs *pThis, LPWSTR *ppwcStr);
} IAfWv2MsgArgsVtbl;
struct IAfWv2MsgArgs { const IAfWv2MsgArgsVtbl *lpVtbl; };

typedef struct IAfWv2MsgHandlerVtbl
{
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(IAfWv2MsgHandler *pThis, REFIID riid, void **ppv);
  ULONG(STDMETHODCALLTYPE *AddRef)(IAfWv2MsgHandler *pThis);
  ULONG(STDMETHODCALLTYPE *Release)(IAfWv2MsgHandler *pThis);
  HRESULT(STDMETHODCALLTYPE *Invoke)(IAfWv2MsgHandler *pThis, IAfWv2 *pSender,
                                     IAfWv2MsgArgs *pArgs);
} IAfWv2MsgHandlerVtbl;
struct IAfWv2MsgHandler { const IAfWv2MsgHandlerVtbl *lpVtbl; };

typedef struct IAfWv2EnvVtbl
{
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(IAfWv2Env *pThis, REFIID riid, void **ppv);
  ULONG(STDMETHODCALLTYPE *AddRef)(IAfWv2Env *pThis);
  ULONG(STDMETHODCALLTYPE *Release)(IAfWv2Env *pThis);
  HRESULT(STDMETHODCALLTYPE *CreateCoreWebView2Controller)(IAfWv2Env *pThis, HWND hParent,
                                                           IAfWv2CtrlDone *pHandler);
  void *pvCreateWebResourceResponse;
  HRESULT(STDMETHODCALLTYPE *get_BrowserVersionString)(IAfWv2Env *pThis, LPWSTR *ppwcVer);
  void *pvAddNewVer;
  void *pvRemNewVer;
} IAfWv2EnvVtbl;
struct IAfWv2Env { const IAfWv2EnvVtbl *lpVtbl; };

typedef struct IAfWv2Env3Vtbl
{
  IAfWv2EnvVtbl stBase;
  void *pvCreateWebResourceRequest;
  HRESULT(STDMETHODCALLTYPE *CreateCoreWebView2CompositionController)(IAfWv2Env3 *pThis,
                                                                      HWND hParent,
                                                                      IAfWv2CompDone *pHandler);
  void *pvCreateCoreWebView2PointerInfo;
} IAfWv2Env3Vtbl;
struct IAfWv2Env3 { const IAfWv2Env3Vtbl *lpVtbl; };

typedef struct IAfWv2CtrlVtbl
{
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(IAfWv2Ctrl *pThis, REFIID riid, void **ppv);
  ULONG(STDMETHODCALLTYPE *AddRef)(IAfWv2Ctrl *pThis);
  ULONG(STDMETHODCALLTYPE *Release)(IAfWv2Ctrl *pThis);
  HRESULT(STDMETHODCALLTYPE *get_IsVisible)(IAfWv2Ctrl *pThis, BOOL *pbVis);
  HRESULT(STDMETHODCALLTYPE *put_IsVisible)(IAfWv2Ctrl *pThis, BOOL bVis);
  HRESULT(STDMETHODCALLTYPE *get_Bounds)(IAfWv2Ctrl *pThis, RECT *pstRect);
  HRESULT(STDMETHODCALLTYPE *put_Bounds)(IAfWv2Ctrl *pThis, RECT stRect);
  void *apvSlot7to22[16];
  HRESULT(STDMETHODCALLTYPE *NotifyParentWindowPositionChanged)(IAfWv2Ctrl *pThis);
  HRESULT(STDMETHODCALLTYPE *Close)(IAfWv2Ctrl *pThis);
  HRESULT(STDMETHODCALLTYPE *get_CoreWebView2)(IAfWv2Ctrl *pThis, IAfWv2 **ppWv);
} IAfWv2CtrlVtbl;
struct IAfWv2Ctrl { const IAfWv2CtrlVtbl *lpVtbl; };

typedef struct IAfWv2Ctrl2Vtbl
{
  IAfWv2CtrlVtbl stBase;
  HRESULT(STDMETHODCALLTYPE *get_DefaultBackgroundColor)(IAfWv2Ctrl2 *pThis,
                                                         af_wv2_color_st *pstCol);
  HRESULT(STDMETHODCALLTYPE *put_DefaultBackgroundColor)(IAfWv2Ctrl2 *pThis,
                                                         af_wv2_color_st stCol);
} IAfWv2Ctrl2Vtbl;
struct IAfWv2Ctrl2 { const IAfWv2Ctrl2Vtbl *lpVtbl; };

typedef struct IAfWv2CompCtrlVtbl
{
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(IAfWv2CompCtrl *pThis, REFIID riid, void **ppv);
  ULONG(STDMETHODCALLTYPE *AddRef)(IAfWv2CompCtrl *pThis);
  ULONG(STDMETHODCALLTYPE *Release)(IAfWv2CompCtrl *pThis);
  HRESULT(STDMETHODCALLTYPE *get_RootVisualTarget)(IAfWv2CompCtrl *pThis, IUnknown **ppTarget);
  HRESULT(STDMETHODCALLTYPE *put_RootVisualTarget)(IAfWv2CompCtrl *pThis, IUnknown *pTarget);
  HRESULT(STDMETHODCALLTYPE *SendMouseInput)(IAfWv2CompCtrl *pThis, int iEventKind,
                                             int iVirtualKeys, UINT32 u32MouseData, POINT stPt);
  void *apvSlot6to10[5];
} IAfWv2CompCtrlVtbl;
struct IAfWv2CompCtrl { const IAfWv2CompCtrlVtbl *lpVtbl; };

typedef struct IAfWv2Vtbl
{
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(IAfWv2 *pThis, REFIID riid, void **ppv);
  ULONG(STDMETHODCALLTYPE *AddRef)(IAfWv2 *pThis);
  ULONG(STDMETHODCALLTYPE *Release)(IAfWv2 *pThis);
  void *pvGetSettings;
  void *pvGetSource;
  HRESULT(STDMETHODCALLTYPE *Navigate)(IAfWv2 *pThis, LPCWSTR pwcUri);
  HRESULT(STDMETHODCALLTYPE *NavigateToString)(IAfWv2 *pThis, LPCWSTR pwcHtml);
  void *apvSlot7to26[20];
  HRESULT(STDMETHODCALLTYPE *AddScriptToExecuteOnDocumentCreated)(IAfWv2 *pThis, LPCWSTR pwcJs,
                                                                  IUnknown *pHandler);
  void *pvRemScript;
  HRESULT(STDMETHODCALLTYPE *ExecuteScript)(IAfWv2 *pThis, LPCWSTR pwcJs, IUnknown *pHandler);
  void *pvCapturePreview;
  void *pvReload;
  HRESULT(STDMETHODCALLTYPE *PostWebMessageAsJson)(IAfWv2 *pThis, LPCWSTR pwcJson);
  HRESULT(STDMETHODCALLTYPE *PostWebMessageAsString)(IAfWv2 *pThis, LPCWSTR pwcStr);
  HRESULT(STDMETHODCALLTYPE *add_WebMessageReceived)(IAfWv2 *pThis, IAfWv2MsgHandler *pHandler,
                                                     af_wv2_reg_token_st *pstTok);
  HRESULT(STDMETHODCALLTYPE *remove_WebMessageReceived)(IAfWv2 *pThis, af_wv2_reg_token_st stTok);
  void *apvSlot36to60[25];
} IAfWv2Vtbl;
struct IAfWv2 { const IAfWv2Vtbl *lpVtbl; };

typedef struct IAfWv2_3Vtbl
{
  IAfWv2Vtbl stBase;
  void *apvSlot61to70[10];
  HRESULT(STDMETHODCALLTYPE *SetVirtualHostNameToFolderMapping)(IAfWv2_3 *pThis, LPCWSTR pwcHost,
                                                                LPCWSTR pwcFolder,
                                                                int iAccessKind);
  HRESULT(STDMETHODCALLTYPE *ClearVirtualHostNameToFolderMapping)(IAfWv2_3 *pThis, LPCWSTR pwcHost);
} IAfWv2_3Vtbl;
struct IAfWv2_3 { const IAfWv2_3Vtbl *lpVtbl; };

/* ---- 2. 跨模块共享消息载荷与内部函数声明（全带 dm_in/dm_out/dm_io，参数 <= 5） ---- */

typedef struct af_vw_win_open_req
{
  uint64 u64Gen;
  char acTitle[96];
  uint16 u16W;
  uint16 u16H;
  bool_t bChroma444;
} af_vw_win_open_req_st;

/* app 模块辅助与 WebView2 桥接 */
int af_vw_win_u8_to_w(dm_in const char *pcU8, dm_out wchar_t *pwcOut, dm_in size_t uCap);
int af_vw_win_w_to_u8(dm_in const wchar_t *pwcIn, dm_out char *pcOut, dm_in size_t uCap);
HWND af_vw_win_msg_hwnd(void);
HWND af_vw_win_console_hwnd(void);
bool_t af_vw_win_open_console_shell(void);
const char *af_vw_win_ui_dir(void);
void af_vw_win_win_cnt_delta(dm_in int32 i32Delta);
bool_t af_vw_win_probe_webview(dm_out char *pcVer, dm_in size_t uCap);
bool_t af_vw_win_handle_ctrl_done(dm_in HRESULT hrRes, dm_io IAfWv2Ctrl *pCtrl,
                                  dm_in bool_t bAllowDialog);
IAfWv2Env *af_vw_win_wv2_env(void);
int af_vw_win_setup_wv2(dm_io IAfWv2 *pWv, dm_in bool_t bIsHud, dm_in const wchar_t *pwcUrl);
void af_vw_win_bind_hud_wv(dm_io IAfWv2 *pWv, dm_io IAfWv2Ctrl *pCtrl, dm_io IAfWv2CompCtrl *pComp);
void af_vw_win_ui_eval_js(dm_in const char *pcTarget, dm_in const char *pcJs);
void af_vw_win_cmd_reply(dm_in uint64 u64ReqId, dm_in const char *pcJson);
const GUID *af_vw_win_app_iid(dm_in uint32 u32Kind);
int af_vw_win_wrap_reply_json(dm_in uint64 u64ReqId, dm_in const char *pcJson,
                              dm_out char *pcOut, dm_in size_t uCap);
HICON af_vw_win_load_app_icon(dm_in HINSTANCE hInst, dm_in int iCx, dm_in int iCy);
void af_vw_win_request_toggle_fullscreen(void);
void af_vw_win_request_quit(void);
void af_vw_win_set_warm_resident(dm_in bool_t bEnable);

/* app <-> wv2 子模块内部桥接（af_vw_win_app.c <-> af_vw_win_wv2.c） */
wchar_t *af_vw_win_u8_to_w_alloc(dm_in const char *pcU8);
const char *af_vw_win_data_dir(void);
void af_vw_win_note_wv2_ready_ns(dm_in uint64 u64Ns);
void af_vw_win_on_ui_ready(void);
void af_vw_win_wv2_init(void);
void af_vw_win_wv2_fini(void);
void af_vw_win_wv2_ensure_env_on_ui(void);
void af_vw_win_wv2_close_console(void);
void af_vw_win_wv2_reset_con_max(void);
void af_vw_win_wv2_layout_console(dm_in HWND hWnd);
void af_vw_win_wv2_notify_win_state(dm_in HWND hWnd);
void af_vw_win_wv2_set_con_ctrl_vis(dm_in bool_t bVisible, dm_in HWND hWnd);
void af_vw_win_wv2_notify_console_vis(dm_in bool_t bVisible);
void af_vw_win_wv2_notify_parent_pos(void);
void af_vw_win_wv2_handle_eval_msg(dm_io void *pvMsg);
void af_vw_win_wv2_handle_reply_msg(dm_io void *pvMsg);

/* gfx 模块（DXGI / MF HEVC / DirectComposition / HUD 穿透） */
const GUID *af_vw_win_gfx_iid(dm_in uint32 u32Kind);
int af_vw_win_gfx_open(dm_in uint64 u64Gen, dm_in const char *pcTitle, dm_in uint16 u16W,
                       dm_in uint16 u16H, dm_in bool_t bChroma444);
void af_vw_win_gfx_close(dm_in uint64 u64Gen);
int af_vw_win_gfx_submit(dm_in const af_cli_vid_frame_st *pstFrame);
void af_vw_win_gfx_set_hit_rects(dm_in const af_vw_hit_rect_st *pastRects, dm_in uint32 u32Cnt);
void af_vw_win_gfx_probe(dm_out af_vw_codec_probe_st *pstOut);
void af_vw_win_gfx_open_on_ui(dm_io af_vw_win_open_req_st *pstReq);
void af_vw_win_gfx_close_on_ui(dm_in uint64 u64Gen);
void af_vw_win_gfx_present_on_ui(void);
void af_vw_win_gfx_update_cursor_on_ui(void);
void af_vw_win_gfx_set_fullscreen_on_ui(dm_in bool_t bFull);
void af_vw_win_gfx_toggle_fullscreen_on_ui(void);
bool_t af_vw_win_gfx_is_fullscreen(void);
void af_vw_win_gfx_attach_hud_wv(dm_io IAfWv2Env *pEnv);
void af_vw_win_gfx_fini(void);
HWND af_vw_win_gfx_hwnd(void);
bool_t af_vw_win_gfx_content_rect(dm_out af_cli_hit_rect_st *pstRect);
bool_t af_vw_win_gfx_hit_test_hud(dm_in int32 i32Px, dm_in int32 i32Py);
uint32 af_vw_win_gfx_queued_count(void);
uint32 af_vw_win_gfx_prebuf_kept(void);

/* input 模块（WH_KEYBOARD_LL / WM_INPUT / 逃生热键 / 剪贴板） */
void af_vw_win_input_init(dm_in HWND hMsgWnd);
void af_vw_win_input_fini(void);
void af_vw_win_input_set_stream_hwnd(dm_in HWND hStreamWnd);
void af_vw_win_input_set_inhibit(dm_in bool_t bEnable);
void af_vw_win_input_on_focus_gain(dm_in HWND hWnd);
void af_vw_win_input_on_focus_lost(void);
void af_vw_win_input_on_capture_changed(dm_in HWND hWnd);
bool_t af_vw_win_input_has_btn_held(void);
void af_vw_win_input_refresh_ime(dm_in HWND hWnd);
void af_vw_win_input_on_ime_start(void);
void af_vw_win_input_on_ime_end(dm_in HWND hWnd);
void af_vw_win_input_on_ime_result(dm_in HWND hWnd);
void af_vw_win_input_paste_local(dm_in HWND hWnd);
void af_vw_win_input_on_raw(dm_in HWND hWnd, dm_in LPARAM lParam);
void af_vw_win_input_on_mouse_move(dm_in HWND hWnd, dm_in int32 i32X, dm_in int32 i32Y);
void af_vw_win_input_on_mouse_btn(dm_in HWND hWnd, dm_in uint8 u8Btn, dm_in bool_t bDown,
                                  dm_in int32 i32X, dm_in int32 i32Y);
void af_vw_win_input_on_wheel(dm_in bool_t bHoriz, dm_in int32 i32Delta);
void af_vw_win_input_on_char(dm_in WPARAM wParam);
void af_vw_win_input_on_clipboard(dm_in HWND hWnd);
uint16 af_vw_win_vk_to_hid(dm_in uint16 u16Vk, dm_in bool_t bExt);
bool_t af_vw_win_process_key_event(dm_in uint16 u16Vk, dm_in bool_t bExt, dm_in bool_t bDown,
                                   dm_out bool_t *pbEscape, dm_out bool_t *pbToggleFs);
bool_t af_vw_win_input_on_wnd_key(dm_in UINT uMsg, dm_in WPARAM wParam, dm_in LPARAM lParam);
void af_vw_win_reset_key_state(void);
void af_vw_win_input_on_fs_changed(void);
bool_t af_vw_win_try_fs_hotkey(dm_in uint16 u16Vk, dm_in bool_t bDown, dm_in uint8 u8LiveMods,
                               dm_in uint64 u64NowMs, dm_out bool_t *pbFire);

/* media 模块（WASAPI 播/采 + CredMan + 电池 + mDNS） */
int af_vw_win_secret_set(dm_in const char *pcKey, dm_in const char *pcVal);
int af_vw_win_secret_get(dm_in const char *pcKey, dm_out char *pcBuf, dm_in size_t uCap);
int af_vw_win_secret_del(dm_in const char *pcKey);
int af_vw_win_cred_map_err(dm_in DWORD dwErr);
int af_vw_win_mdns_browse(dm_in uint32 u32TimeoutMs, dm_out af_cli_mdns_item_st *pastOut,
                          dm_in uint32 u32Cap, dm_out uint32 *pu32Count);
void af_vw_win_probe_caps(dm_out af_cli_caps_st *pstCaps);
int af_vw_win_biometric_auth(dm_in const char *pcReason, dm_out char *pcErrCode, dm_in size_t uCap);
int af_vw_win_audio_play(dm_in const af_cli_aud_pcm_st *pstPcm);
int af_vw_win_audio_mic_ctrl(dm_in bool_t bEnable, dm_in bool_t bLoopbackGuard);
void af_vw_win_audio_fini(void);
void af_vw_win_on_power_broadcast(dm_in WPARAM wParam);
void af_vw_win_parse_power_status(dm_in const SYSTEM_POWER_STATUS *pstSt, dm_out bool_t *pbHasBat,
                                  dm_out int32 *pi32Pct, dm_out bool_t *pbChg);
bool_t af_vw_win_mic_is_loopback_name(dm_in const char *pcName);

#ifdef __cplusplus
}
#endif

#endif /* AF_VW_WIN_INTERNAL_H */
