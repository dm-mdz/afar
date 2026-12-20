/**
 * @file    af_vw_mac_internal.h
 * @brief   macOS afar-viewer 内部跨模块契约（Apache-2.0，零 OS 头，全函数 <= 5 参）。
 *          SPDX-License-Identifier: Apache-2.0
 */
#ifndef AF_VW_MAC_INTERNAL_H
#define AF_VW_MAC_INTERNAL_H

#include "af_viewer_plat.h"
#include <dm/type.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define AF_VW_MAC_PATH_MAX     512u
#define AF_VW_MAC_HUD_RECT_MAX 32u

typedef struct af_vw_mac_cfg
{
  char acUiDir[AF_VW_MAC_PATH_MAX];
  char acDataDir[AF_VW_MAC_PATH_MAX];
  char acDeviceName[128];
  void (*pfOnAllWindowsClosed)(void);
} af_vw_mac_cfg_st;

/* ---- app 模块（af_vw_mac_app.m） ---- */
const af_vw_mac_cfg_st *af_vw_mac_get_cfg(void);
void af_vw_mac_configure_webview_cfg(dm_io void *pvWkCfg);
void af_vw_mac_register_hud_webview(dm_in void *pvWebView, dm_in bool_t bLoaded);
void af_vw_mac_set_stream_open(dm_in bool_t bOpen);
void af_vw_mac_ui_eval_js(dm_in const char *pcTarget, dm_in const char *pcJs);
void af_vw_mac_cmd_reply(dm_in uint64 u64ReqId, dm_in const char *pcJson);
bool_t af_vw_mac_resolve_ui_file(dm_in const char *pcUiDir, dm_in const char *pcRelPath,
                                 dm_out char *pcOut, dm_in size_t uCap);

/* ---- gfx 模块（af_vw_mac_gfx.m） ---- */
int af_vw_mac_stream_open(dm_in uint64 u64Gen, dm_in const char *pcTitle, dm_in uint16 u16W,
                          dm_in uint16 u16H, dm_in bool_t bChroma444);
void af_vw_mac_stream_close(dm_in uint64 u64Gen);
int af_vw_mac_video_submit(dm_in const af_cli_vid_frame_st *pstFrame);
void af_vw_mac_gfx_fini(void);
bool_t af_vw_mac_gfx_is_stream_key_window(void);
void af_vw_mac_gfx_toggle_fullscreen(void);
bool_t af_vw_mac_gfx_is_fullscreen(void);
bool_t af_vw_mac_gfx_hit_test_point(dm_in double dViewX, dm_in double dViewY, dm_in double dViewH,
                                    dm_in const af_vw_hit_rect_st *pastRects, dm_in uint32 u32Cnt);
void af_vw_mac_gfx_probe_hevc(dm_out bool_t *pbHevc420, dm_out bool_t *pbHevc444);

/* ---- input 模块（af_vw_mac_input.m） ---- */
void af_vw_mac_input_init(void);
void af_vw_mac_input_fini(void);
void af_vw_mac_input_on_stream_active(dm_in bool_t bActive);
void af_vw_mac_input_on_become_key(void);
void af_vw_mac_input_on_resign_key(void);
void af_vw_mac_input_reset_state(void);
bool_t af_vw_mac_input_has_active_tap(void);
void af_vw_mac_input_set_ime_composing(dm_in bool_t bComposing);
void af_vw_mac_input_on_ime_commit(dm_in const char *pcUtf8);
void af_vw_mac_input_refresh_ime_source(void);
void af_vw_mac_input_request_paste_local(void);
uint16 af_vw_mac_cgkey_to_hid(dm_in uint16 u16CgKey);
bool_t af_vw_mac_input_check_escape_mask(dm_in uint8 u8ModMask, dm_in uint16 u16Hid,
                                         dm_in bool_t bDown);
bool_t af_vw_mac_input_check_fullscreen_mask(dm_in uint8 u8ModMask, dm_in uint16 u16Hid,
                                             dm_in bool_t bDown);
bool_t af_vw_mac_input_process_key(dm_in uint16 u16CgKey, dm_in bool_t bDown,
                                   dm_in bool_t bFlagsChanged, dm_in uint64 u64CgFlags,
                                   dm_out bool_t *pbEscTriggered);
void af_vw_mac_input_handle_mouse_move(dm_in float fNx, dm_in float fNy, dm_in int32 i32Dx,
                                       dm_in int32 i32Dy);
void af_vw_mac_input_handle_mouse_btn(dm_in uint8 u8Btn, dm_in bool_t bDown, dm_in float fNx,
                                      dm_in float fNy);
void af_vw_mac_input_handle_scroll(dm_in int32 i32Wx, dm_in int32 i32Wy);
void af_vw_mac_input_handle_scroll_raw(dm_in double dDx, dm_in double dDy, dm_in bool_t bPrecise);

/* ---- media 模块（af_vw_mac_media.m） ---- */
void af_vw_mac_media_init(void);
void af_vw_mac_media_fini(void);
void af_vw_mac_media_stop_audio(void);
void af_vw_mac_media_set_audio_accepting(dm_in bool_t bAccept);
void af_vw_mac_media_set_display_sleep_inhibit(dm_in bool_t bEnable);
bool_t af_vw_mac_media_is_out_running(void);
int af_vw_mac_secret_set(dm_in const char *pcKey, dm_in const char *pcVal);
int af_vw_mac_secret_get(dm_in const char *pcKey, dm_out char *pcBuf, dm_in size_t uCap);
int af_vw_mac_secret_del(dm_in const char *pcKey);
int af_vw_mac_keychain_map_status(dm_in int32 i32OsStatus);
int af_vw_mac_mdns_browse(dm_in uint32 u32TimeoutMs, dm_out af_cli_mdns_item_st *pastOut,
                          dm_in uint32 u32Cap, dm_out uint32 *pu32Count);
void af_vw_mac_probe_caps(dm_out af_cli_caps_st *pstCaps);
void af_vw_mac_probe_battery(dm_out bool_t *pbHasBat, dm_out int32 *pi32Pct,
                             dm_out bool_t *pbCharging);
int af_vw_mac_biometric_auth(dm_in const char *pcReason, dm_out char *pcErrCode,
                             dm_in size_t uCap);
int af_vw_mac_audio_play(dm_in const af_cli_aud_pcm_st *pstPcm);
int af_vw_mac_audio_mic_ctrl(dm_in bool_t bEnable, dm_in bool_t bLoopbackGuard);
bool_t af_vw_mac_audio_uid_is_loopback(dm_in const char *pcUid, dm_in const char *pcName);

#ifdef __cplusplus
}
#endif

#endif /* AF_VW_MAC_INTERNAL_H */
