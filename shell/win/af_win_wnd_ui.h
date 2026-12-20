/**
 ******************************************************************************
 * @file    af_win_wnd_ui.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AF-031 Windows 状态与配对界面纯数据模型、布局命中与 GDI+ 现代卡片渲染内部契约。
 ******************************************************************************
 */
#ifndef AF_WIN_WND_UI_H
#define AF_WIN_WND_UI_H

#include "af_ui_ipc.h"
#include "plat/af_plat.h"

#include <windows.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define AF_WIN_DEV_MAX     32u
#define AF_WIN_HIT_MAX     96u
#define AF_WIN_UI_CLIENT_W 480

typedef struct af_win_dev_item
{
  char acId[40];
  char acName[65];
  char acDate[32];
  bool_t bShowing;
} af_win_dev_item_st;

typedef struct af_win_disp_item
{
  uint32 u32Id;
  uint32 u32W;
  uint32 u32H;
  bool_t bPrimary;
  bool_t bVirtual;
  char acName[65];
} af_win_disp_item_st;

typedef enum af_win_svc_state
{
  AF_WIN_SVC_NOT_INSTALLED = 0,
  AF_WIN_SVC_STOPPED = 1,
  AF_WIN_SVC_RUNNING = 2
} af_win_svc_state_et;

typedef struct af_win_sys_probe
{
  bool_t bVddReady;
  af_win_svc_state_et eSvcState;
  bool_t bAudioMicReady;
  bool_t bAudioLoopReady;
  bool_t bAdmin;
  bool_t bUsbWired;
  bool_t bAutostart;
  uint16 u16Port;
  char acHostName[65];
  char acLanIps[160];
  uint32 u32DispCnt;
  uint32 u32ActiveDispId;
  af_win_disp_item_st astDisps[AF_DISP_MAX];
} af_win_sys_probe_st;

typedef struct af_win_view
{
  char acVersion[32];
  char acName[65];
  char acCode[16];
  uint64 u64PairLeft;
  uint64 u64PairLock;
  char acPairDone[65];
  char acShowing[65];
  char acError[128];
  uint32 u32DevCnt;
  af_win_dev_item_st astDevs[AF_WIN_DEV_MAX];
} af_win_view_st;

typedef enum af_win_hit_kind
{
  AF_HIT_NONE = 0,
  AF_HIT_PAIR_TOGGLE,
  AF_HIT_PAIR_ROTATE,
  AF_HIT_DEV_DISCONNECT,
  AF_HIT_DEV_UNPAIR,
  AF_HIT_ELEVATE,
  AF_HIT_DISP_SELECT,
  AF_HIT_AUTOSTART,
  AF_HIT_REFRESH,
  AF_HIT_MODAL_YES,
  AF_HIT_MODAL_NO,
  AF_HIT_MODAL_BACKDROP
} af_win_hit_kind_et;

typedef struct af_win_hit_rect
{
  RECT stRc; /* Logical DIP coordinates */
  af_win_hit_kind_et eKind;
  int32 i32Index;
} af_win_hit_rect_st;

typedef struct af_win_ui_state
{
  bool_t bZh;
  af_win_view_st stView;
  af_win_sys_probe_st stSys;
  bool_t bModalOpen;
  char acModalDevId[40];
  char acModalDevName[65];
  int32 i32HoverIdx;
  int32 i32PressIdx;
  int32 i32ScrollDip;
} af_win_ui_state_st;

typedef struct af_win_ui_layout
{
  int32 i32ClientW;
  int32 i32ContentH;
  RECT stHeroRc;
  RECT stErrRc;
  RECT stPairCardRc;
  RECT stPairBtnPrimaryRc;
  RECT stPairBtnRotateRc;
  RECT stDevCardRc;
  RECT stSysCardRc;
  RECT stDispBtnRc;
  RECT stElevBtnRc;
  RECT stFooterRc;
  RECT stAutoHitRc;
  RECT stRefreshHitRc;
  RECT stModalBoxRc;
  RECT stModalYesRc;
  RECT stModalNoRc;
  uint32 u32HitCnt;
  af_win_hit_rect_st astHits[AF_WIN_HIT_MAX];
} af_win_ui_layout_st;

/* 跨模块内部共享辅助（由 af_win_tray.c 提供） */
extern bool_t af_win_tray_is_autostart(void);
extern void af_win_tray_toggle_autostart(void);
extern bool_t af_win_tray_relaunch_elevated(void);
extern void af_win_tray_get_snap(af_menu_snap_st *pstOut);
extern void af_win_tray_quit_viewer(void);

/* 控端启动降权与用户目录辅助（由 af_win_app.c 提供） */
bool_t af_win_path_is_systemprofile(dm_in const char *pcPath);
int af_win_format_viewer_cmd(dm_in const char *pcViewerExe, dm_in const char *pcDataDir,
                             dm_out wchar_t *pwcOut, dm_in size_t uCap);
int af_win_resolve_viewer_data_dir(dm_in const char *pcConfigured, dm_in HANDLE hUserTok,
                                   dm_out char *pcOut, dm_in size_t uCap);
bool_t af_win_query_session_user_token(dm_out HANDLE *phTokOut);

/* 模型解析、真实系统状态探针与纯逻辑排版（af_win_wnd_model.c） */
void af_win_ui_parse_view(dm_in const char *pcJson, dm_out af_win_view_st *pstOut);
void af_win_ui_probe_sys(dm_out af_win_sys_probe_st *pstOut, dm_in uint32 u32ActiveDispId);
void af_win_ui_format_code(dm_in const char *pcCode, dm_in bool_t bOpen, dm_out char *pcOut,
                           dm_in size_t uCap);
void af_win_ui_format_mmss(dm_in uint64 u64Sec, dm_out char *pcOut, dm_in size_t uCap);
uint32 af_win_ui_healthy_count(dm_in const af_win_sys_probe_st *pstSys);
const af_win_dev_item_st *af_win_ui_active_dev(dm_in const af_win_view_st *pstView);
void af_win_ui_disp_label(dm_in const af_win_disp_item_st *pstDisp, dm_in uint32 u32Idx,
                          dm_in bool_t bZh, dm_out char *pcOut, dm_in size_t uCap);
void af_win_ui_compute_layout(dm_in const af_win_ui_state_st *pstSt, dm_in int32 i32ClientW,
                              dm_in int32 i32ViewH, dm_out af_win_ui_layout_st *pstOut);
int32 af_win_ui_hit_test(dm_in const af_win_ui_layout_st *pstLay, dm_in int32 i32DipX,
                         dm_in int32 i32DipY, dm_in bool_t bModalOpen);

/* 现代纯白线稿卡片 GDI+ / ClearType 渲染器（af_win_wnd_draw.c） */
bool_t af_win_draw_startup(void);
void af_win_draw_shutdown(void);
void af_win_draw_render(dm_in HDC hDc, dm_in int iPxW, dm_in int iPxH, dm_in UINT uDpi,
                        dm_in const af_win_ui_state_st *pstSt,
                        dm_in const af_win_ui_layout_st *pstLay);
bool_t af_win_draw_save_bmp(dm_in const af_win_ui_state_st *pstSt, dm_in UINT uDpi,
                            dm_in const wchar_t *pwcPath);

#ifdef __cplusplus
}
#endif

#endif /* AF_WIN_WND_UI_H */
