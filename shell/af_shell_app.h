/**
 ******************************************************************************
 * @file    af_shell_app.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   B2 [NSApp run] 唯一主控壳入口与 DMG 自升级纯逻辑契约（DD-01 §3）。
 ******************************************************************************
 */
#ifndef AF_SHELL_APP_H
#define AF_SHELL_APP_H

#include "base/af_rt.h"

#ifdef __cplusplus
extern "C"
{
#endif

typedef struct af_shell_run_cfg
{
  int argc;
  char **argv;
  const af_rt_cfg_st *pstDmCfg;
  const af_rt_module_st *pastMods;
  uint uiModCount;
  bool_t bNoMenubar;
  void (*pfOnWakeExisting)(void);
} af_shell_run_cfg_st;

typedef enum af_bundle_action
{
  AF_BUNDLE_ACT_NONE = 0,
  AF_BUNDLE_ACT_DRAG_PROMPT,
  AF_BUNDLE_ACT_UPGRADED,
  AF_BUNDLE_ACT_SAME_OR_OLDER,
  AF_BUNDLE_ACT_UPGRADE_FAILED,
  AF_BUNDLE_ACT_INSTALLED_AND_WOKEN
} af_bundle_action_et;

typedef struct af_bundle_ops
{
  bool_t (*pfIsRunning)(void *pvCtx, char *pcVerOut, size_t uCap);
  int (*pfReplaceApp)(void *pvCtx, const char *pcSrcApp, const char *pcDstApp);
  void (*pfOpenApp)(void *pvCtx, const char *pcDstApp);
  void (*pfShowDragAlert)(void *pvCtx);
  void (*pfShowSameVerAlert)(void *pvCtx, const char *pcCurVer);
  int (*pfEnsureInstalled)(void *pvCtx, const char *pcExePath);
  int (*pfWakeRunning)(void *pvCtx);
} af_bundle_ops_st;

typedef struct af_bundle_launch_cb
{
  int (*pfEnsureInstalled)(dm_in const char *pcExePath);
  int (*pfWakeRunning)(void);
} af_bundle_launch_cb_st;

bool_t af_shell_ver_newer(dm_in const char *pcNewVer, dm_in const char *pcCurVer);
bool_t af_shell_in_applications(dm_in const char *pcAppPath);
bool_t af_shell_find_app_bundle(dm_in const char *pcExePath, dm_out char *pcAppOut,
                                dm_in size_t uCap);
af_bundle_action_et af_shell_launch_bundle_ex(dm_in const char *pcAppPath,
                                              dm_in const char *pcExePath,
                                              dm_in const char *pcNewVer,
                                              dm_in const af_bundle_ops_st *pstOps,
                                              dm_io void *pvCtx);
af_bundle_action_et af_shell_launch_bundle(dm_in const char *pcAppPath, dm_in const char *pcExePath,
                                           dm_in const char *pcNewVer,
                                           dm_in const af_bundle_launch_cb_st *pstCb);
#define AF_SHELL_WIN_SETUP   (1u << 0)
#define AF_SHELL_WIN_ARRANGE (1u << 1)

void af_shell_policy_set_win(dm_in uint32 u32WinBit, dm_in bool_t bVisible);
uint32 af_shell_policy_visible_mask(void);
bool_t af_shell_policy_is_regular(void);

int af_shell_run_app(dm_in const af_shell_run_cfg_st *pstCfg);

#ifdef __cplusplus
}
#endif

#endif /* AF_SHELL_APP_H */
