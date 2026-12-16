/**
 ******************************************************************************
 * @file    af_modules.h
 * @author  Afar_C
 * @version 2.0.0
 * @brief   Afar v0.6 全局模块号、LinkID、内存标签、事件号与统一错误码分配表（DD v2.1 §1）。
 ******************************************************************************
 */
#ifndef AF_MODULES_H
#define AF_MODULES_H

#include "base/af_rt.h"

#ifdef __cplusplus
extern "C"
{
#endif

#define AF_VERSION             "0.6.3"
#define AF_DEFAULT_PORT        47911u
#define AF_DEFAULT_BITRATE_BPS 12000000u

/* ---- 1. 模块号（11 个，紧接 libdm 0..15 保留段） ---- */
#define AF_MOD_AUTH            16u
#define AF_MOD_DISPLAY         17u
#define AF_MOD_SIDECAR         18u
#define AF_MOD_POWER           19u
#define AF_MOD_KBD             20u
#define AF_MOD_ENV             21u
#define AF_MOD_SESSION         22u
#define AF_MOD_SETUP           23u
#define AF_MOD_STREAM          24u
#define AF_MOD_INPUT           25u
#define AF_MOD_AUDIO           26u

/* ---- 2. 模块内 LinkID 总表 ---- */
#define AF_LINK_CLI_PAIR_CODE  AF_MOD_LINKID(AF_MOD_AUTH, 0x01u)
#define AF_LINK_UI_PAIR_OPEN   AF_MOD_LINKID(AF_MOD_AUTH, 0x02u)
#define AF_LINK_UI_PAIR_CLOSE  AF_MOD_LINKID(AF_MOD_AUTH, 0x03u)
#define AF_LINK_UI_UNPAIR      AF_MOD_LINKID(AF_MOD_AUTH, 0x04u)

#define AF_LINK_DISP_MAIN_DONE AF_MOD_LINKID(AF_MOD_DISPLAY, 0x01u)
#define AF_LINK_DISP_RECONF    AF_MOD_LINKID(AF_MOD_DISPLAY, 0x02u)
#define AF_LINK_DISP_PHYS_UI   AF_MOD_LINKID(AF_MOD_DISPLAY, 0x03u)
#define AF_LINK_DISP_LAYOUT_MSG AF_MOD_LINKID(AF_MOD_DISPLAY, 0x04u)

#define AF_LINK_SC_MAIN_DONE   AF_MOD_LINKID(AF_MOD_SIDECAR, 0x01u)

#define AF_LINK_KBD_PAIR_CB    AF_MOD_LINKID(AF_MOD_KBD, 0x01u)

#define AF_LINK_ENV_PROBE      AF_MOD_LINKID(AF_MOD_ENV, 0x01u)

#define AF_LINK_UI_ACTION      AF_MOD_LINKID(AF_MOD_SESSION, 0x01u)
#define AF_LINK_QUIT           AF_MOD_LINKID(AF_MOD_SESSION, 0x02u)
#define AF_LINK_CLI_DISCONNECT AF_MOD_LINKID(AF_MOD_SESSION, 0x03u)
#define AF_LINK_CLI_DIAG       AF_MOD_LINKID(AF_MOD_SESSION, 0x07u) /* 0x04~0x06 供 session 内部定时器使用 */
#define AF_LINK_CLI_TRACE      AF_MOD_LINKID(AF_MOD_SESSION, 0x08u)
#define AF_LINK_HTTPS_REQ      AF_MOD_LINKID(AF_MOD_SESSION, 0xF0u)

#define AF_LINK_UI_SETUP_MSG   AF_MOD_LINKID(AF_MOD_SETUP, 0x01u)
#define AF_LINK_CLI_WIN_OPEN   AF_MOD_LINKID(AF_MOD_SETUP, 0x02u)
#define AF_LINK_UI_SETUP_GO    AF_MOD_LINKID(AF_MOD_SETUP, 0x03u)

#define AF_LINK_STREAM_STATE_CB AF_MOD_LINKID(AF_MOD_STREAM, 0x01u)
#define AF_LINK_STREAM_VD_CB    AF_MOD_LINKID(AF_MOD_STREAM, 0x02u)
#define AF_LINK_STREAM_REQ_IDR  AF_MOD_LINKID(AF_MOD_STREAM, 0x03u)

#define AF_LINK_INPUT_SEC_TMR   AF_MOD_LINKID(AF_MOD_INPUT, 0x01u)
#define AF_LINK_INPUT_WD_EV     AF_MOD_LINKID(AF_MOD_INPUT, 0x02u)

#define AF_LINK_AUDIO_STATE_CB  AF_MOD_LINKID(AF_MOD_AUDIO, 0x01u)

/* ---- 3. 应用模块内存标签（遵守 AF_MOD_MEMTAG 自动无冲突派生） ---- */
#define AF_TAG_STREAM          AF_MOD_MEMTAG(AF_MOD_STREAM, 0u)
#define AF_TAG_STREAM_FRAME    AF_MOD_MEMTAG(AF_MOD_STREAM, 1u)
#define AF_TAG_INPUT           AF_MOD_MEMTAG(AF_MOD_INPUT, 0u)
#define AF_TAG_AUDIO           AF_MOD_MEMTAG(AF_MOD_AUDIO, 0u)

/* ---- 4. 内部事件号（避开 0x0001~0x00FF 内核保留段） ---- */
#define AF_EV_AUTH_CHANGED      AF_MOD_LINKID(AF_MOD_AUTH, 0x01u)
#define AF_EV_DISPLAY_CHANGED   AF_MOD_LINKID(AF_MOD_DISPLAY, 0x01u)
#define AF_EV_SIDECAR_CHANGED   AF_MOD_LINKID(AF_MOD_SIDECAR, 0x01u)
#define AF_EV_KBD_CHANGED       AF_MOD_LINKID(AF_MOD_KBD, 0x01u)
#define AF_EV_ENV_UPDATED       AF_MOD_LINKID(AF_MOD_ENV, 0x01u)
#define AF_EV_SETUP_TODO        AF_MOD_LINKID(AF_MOD_SETUP, 0x01u)
#define AF_EV_STREAM_CHANGED    AF_MOD_LINKID(AF_MOD_STREAM, 0x01u)
#define AF_EV_INPUT_SEC_CHANGED AF_MOD_LINKID(AF_MOD_INPUT, 0x01u)
#define AF_EV_AUDIO_CHANGED     AF_MOD_LINKID(AF_MOD_AUDIO, 0x01u)

/* ---- 5. 统一错误码（与 DD-00 §2 / DD v2.1 §1 及 HTTP ErrorResp 1:1 映射） ---- */
#define AF_ERR_BAD_REQ         AF_MOD_ERR(AF_MOD_AUTH, 1)
#define AF_ERR_UNAUTH          AF_MOD_ERR(AF_MOD_AUTH, 2)
#define AF_ERR_WRONG_CODE      AF_MOD_ERR(AF_MOD_AUTH, 3)
#define AF_ERR_LOCKED          AF_MOD_ERR(AF_MOD_AUTH, 4)
#define AF_ERR_PAIR_CLOSED     AF_MOD_ERR(AF_MOD_AUTH, 5)
#define AF_ERR_UPGRADE_REQ     AF_MOD_ERR(AF_MOD_AUTH, 6)
#define AF_ERR_WRONG_PW        AF_MOD_ERR(AF_MOD_AUTH, 7)
#define AF_ERR_NOT_FOUND       AF_MOD_ERR(AF_MOD_AUTH, 8)
#define AF_ERR_INTERNAL        AF_MOD_ERR(AF_MOD_AUTH, 9)
#define AF_ERR_BT_DENIED       AF_MOD_ERR(AF_MOD_KBD, 1)
#define AF_ERR_BT_BUSY         AF_MOD_ERR(AF_MOD_KBD, 2)
#define AF_ERR_CHOOSE_IPAD     AF_MOD_ERR(AF_MOD_SESSION, 1)
#define AF_ERR_NO_IPAD         AF_MOD_ERR(AF_MOD_SESSION, 2)
#define AF_ERR_PERM_SC         AF_MOD_ERR(AF_MOD_STREAM, 1)
#define AF_ERR_STREAM_BUSY     AF_MOD_ERR(AF_MOD_STREAM, 2)
#define AF_ERR_STREAM_STOPPING AF_MOD_ERR(AF_MOD_STREAM, 3)
#define AF_ERR_STREAM_NOT_ACT  AF_MOD_ERR(AF_MOD_STREAM, 4)
#define AF_ERR_PERM_AX         AF_MOD_ERR(AF_MOD_INPUT, 1)
#define AF_ERR_LAYOUT_SINGLE   AF_MOD_ERR(AF_MOD_DISPLAY, 1)
#define AF_ERR_LAYOUT_BUSY     AF_MOD_ERR(AF_MOD_DISPLAY, 2)
#define AF_ERR_AUDIO_NO_DEV    AF_MOD_ERR(AF_MOD_AUDIO, 1)
#define AF_ERR_AUDIO_BUSY      AF_MOD_ERR(AF_MOD_AUDIO, 2)

#ifdef __cplusplus
}
#endif

#endif /* AF_MODULES_H */
