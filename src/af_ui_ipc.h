/**
 ******************************************************************************
 * @file    af_ui_ipc.h
 * @author  Afar_C
 * @version 2.0.0
 * @brief   基础层共享 UI 通信纯数据契约（供业务层与 shell 壳共同包含，零越层依赖）。
 ******************************************************************************
 */
#ifndef AF_UI_IPC_H
#define AF_UI_IPC_H

#include <dm/type.h>

#ifdef __cplusplus
extern "C"
{
#endif

typedef enum af_menu_act
{
  AF_MENU_CONNECT = 1,
  AF_MENU_DISCONNECT,
  AF_MENU_TOGGLE_BOOT_AUTO,
  AF_MENU_TOGGLE_ANTI_UNPLUG,
  AF_MENU_PAIR_NEW,
  AF_MENU_OPEN_SETUP,
  AF_MENU_RESET_SETUP,
  AF_MENU_REOPEN,
  AF_MENU_NOTIFY_DEVICES,
  AF_MENU_OPEN_PERM_SC,
  AF_MENU_OPEN_PERM_AX,
  AF_MENU_SELECT_DISP
} af_menu_act_et;

typedef struct af_ui_action_msg
{
  af_menu_act_et eAct;
  bool_t bVal;
  uint32 u32Val;
} af_ui_action_msg_st;

#define AF_MENU_DISP_MAX 8u

typedef struct af_menu_disp_item
{
  char acKey[64];
  char acName[65];
  bool_t bMain;
} af_menu_disp_item_st;

typedef struct af_menu_snap
{
  uint8 u8IconState;
  char acStatusLine[96];
  bool_t bShowing;
  bool_t bBootAuto;
  bool_t bAntiUnplug;
  uint32 u32TodoCount;
  char acVersion[32];
  bool_t bDirectActive;
  bool_t bPermSc;
  bool_t bPermAx;
  uint32 u32ActiveDispId;
  bool_t bDispMirrored;
  uint32 u32DispCnt;
  af_menu_disp_item_st astDisps[AF_MENU_DISP_MAX];
} af_menu_snap_st;

typedef void (*af_menu_update_cb)(dm_in const af_menu_snap_st *pstSnap);
typedef void (*af_setup_push_cb)(dm_in const char *pcViewJson);
typedef void (*af_setup_win_cb)(dm_in bool_t bShow);
typedef void (*af_layout_push_cb)(dm_in const char *pcLayoutJson);

/* Menu bar display commands. These messages never leave the local DM queue. */
typedef void (*af_phys_ui_reply_cb)(dm_in int iStatus);

typedef struct af_phys_ui_cmd
{
  uint32 u32Id;
  uint32 u32Vendor;
  uint32 u32Model;
  uint32 u32Serial;
  uint32 u32W;
  uint32 u32H;
  uint32 u32Pw;
  uint32 u32Ph;
  uint32 u32Hz100;
  bool_t bAdd;
  af_phys_ui_reply_cb pfReply;
} af_phys_ui_cmd_st;

#ifdef __cplusplus
}
#endif

#endif /* AF_UI_IPC_H */
