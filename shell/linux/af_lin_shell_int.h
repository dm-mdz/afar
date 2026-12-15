/**
 ******************************************************************************
 * @file    af_lin_shell_int.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Linux 桌面壳层冻结内部共享契约（主循环、托盘快照、设置窗、排列窗与剪贴板联动）。
 ******************************************************************************
 */
#ifndef AF_LIN_SHELL_INT_H
#define AF_LIN_SHELL_INT_H

#include "af_ui_ipc.h"
#include "af_shell_app.h"
#include "af_shell_arrange.h"
#include "af_shell_menu.h"
#include "af_shell_win.h"

#ifdef __cplusplus
extern "C"
{
#endif

bool_t af_lin_app_is_headless(void);
void af_lin_app_wake_main(void);
void af_lin_app_request_quit(void);
int af_lin_app_clip_set_png(dm_in const uint8 *pu8Png, dm_in uint32 u32Len);

void af_lin_tray_notify(dm_in const char *pcTitle, dm_in const char *pcBody,
                        dm_in const char *pcTag);
void af_lin_tray_get_snap(dm_out af_menu_snap_st *pstOut);

void af_lin_win_force_close(dm_io void *pvWebView);
void af_lin_win_on_lang_changed(void);
void af_lin_arrange_on_lang_changed(void);
void af_lin_shell_post_action(dm_in af_menu_act_et eAct, dm_in bool_t bVal, dm_in uint32 u32Val);
bool_t af_lin_shell_autostart_enabled(void);
bool_t af_lin_shell_find_ui_file(dm_in const char *pcOverride, dm_in const char *pcName,
                                 dm_out char *pcOut, dm_in size_t uCap);

#ifdef __cplusplus
}
#endif

#endif /* AF_LIN_SHELL_INT_H */
