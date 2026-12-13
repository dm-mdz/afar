/**
 ******************************************************************************
 * @file    af_shell_arrange.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   macOS 独立 540×500 屏幕排列轻窗口 NSWindow + WKWebView 壳契约（AF-002）。
 ******************************************************************************
 */
#ifndef AF_SHELL_ARRANGE_H
#define AF_SHELL_ARRANGE_H

#include "af_ui_ipc.h"

#ifdef __cplusplus
extern "C"
{
#endif

void af_shell_arrange_set_html_path(dm_in const char *pcPath);
void af_shell_arrange_show(dm_in bool_t bShow);
void af_shell_arrange_push_json(dm_in const char *pcJson);
void af_shell_arrange_push(dm_in const char *pcLayoutJson);
void af_shell_arrange_teardown(void);
void af_shell_arrange_destroy(void);
bool_t af_shell_arrange_is_visible(void);
void af_shell_arrange_refresh_lang(void);

#ifdef __cplusplus
}
#endif

#endif /* AF_SHELL_ARRANGE_H */
