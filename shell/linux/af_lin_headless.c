/**
 * @file    af_lin_headless.c
 * @brief   Linux 无头工程编译桩（-DAF_HEADLESS_HOST=ON，仅依赖 gio-2.0/gio-unix-2.0，零 GTK/WebKit）。
 *          SPDX-License-Identifier: Apache-2.0
 */

#include "base/af_rt.h"
#include "af_modules.h"
#include "af_ui_ipc.h"
#include "plat/af_plat.h"
#include "af_lin_shell_int.h"

#include <gio/gio.h>
#include <glib-unix.h>

#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

typedef struct af__hl_core_arg { const af_shell_run_cfg_st *pstCfg; } af__hl_core_arg_st;

static GMainLoop *g_pHlLoop = NULL;
static pthread_t g_tHlCoreTid;
static _Atomic bool_t g_bHlMainRunning = DM_FALSE;
static _Atomic bool_t g_bHlCoreRunning = DM_FALSE;
static _Atomic bool_t g_bHlTerminating = DM_FALSE;
static _Atomic uint32 g_u32HlWinMask = 0u;
static char g_acHlLang[8] = "";
static int g_iHlDmExit = 0;
static int g_iHlDmLastErr = 0;

static void af__hl_parse_ver3(dm_in const char *pcVer, dm_out int aiOut[3]) {
  aiOut[0] = 0; aiOut[1] = 0; aiOut[2] = 0;
  if (NULL == pcVer) { return; }
  if (('v' == pcVer[0]) || ('V' == pcVer[0])) { pcVer++; }
  (void)sscanf(pcVer, "%d.%d.%d", &aiOut[0], &aiOut[1], &aiOut[2]);
}

bool_t af_shell_ver_newer(dm_in const char *pcNewVer, dm_in const char *pcCurVer) {
  int aiNew[3], aiCur[3], i = 0;
  af__hl_parse_ver3(pcNewVer, aiNew);
  af__hl_parse_ver3(pcCurVer, aiCur);
  for (i = 0; i < 3; i++) {
    if (aiNew[i] != aiCur[i]) { return (aiNew[i] > aiCur[i]) ? DM_TRUE : DM_FALSE; }
  }
  return DM_FALSE;
}

bool_t af_shell_in_applications(dm_in const char *pcAppPath) { (void)pcAppPath; return DM_FALSE; }

bool_t af_shell_find_app_bundle(dm_in const char *pcExePath, dm_out char *pcAppOut, dm_in size_t uCap) {
  (void)pcExePath;
  if ((NULL != pcAppOut) && (uCap > 0u)) { pcAppOut[0] = '\0'; }
  return DM_FALSE;
}

af_bundle_action_et af_shell_launch_bundle_ex(dm_in const char *pcAppPath, dm_in const char *pcExePath,
                                              dm_in const char *pcNewVer, dm_in const af_bundle_ops_st *pstOps,
                                              dm_io void *pvCtx) {
  (void)pcAppPath; (void)pcExePath; (void)pcNewVer; (void)pstOps; (void)pvCtx;
  return AF_BUNDLE_ACT_NONE;
}

af_bundle_action_et af_shell_launch_bundle(dm_in const char *pcAppPath, dm_in const char *pcExePath,
                                           dm_in const char *pcNewVer, dm_in const af_bundle_launch_cb_st *pstCb) {
  (void)pcAppPath; (void)pcExePath; (void)pcNewVer; (void)pstCb;
  return AF_BUNDLE_ACT_NONE;
}

void af_shell_policy_set_win(dm_in uint32 u32WinBit, dm_in bool_t bVisible) {
  if (0u == u32WinBit) { return; }
  if (bVisible) { (void)atomic_fetch_or(&g_u32HlWinMask, u32WinBit); }
  else { (void)atomic_fetch_and(&g_u32HlWinMask, ~u32WinBit); }
}

uint32 af_shell_policy_visible_mask(void) { return atomic_load(&g_u32HlWinMask); }
bool_t af_shell_policy_is_regular(void) { return (0u != atomic_load(&g_u32HlWinMask)) ? DM_TRUE : DM_FALSE; }

static gboolean af__hl_drain_idle(gpointer pvData) { (void)pvData; af_plat_drain_main_queue(); return G_SOURCE_REMOVE; }

static void af__hl_wake_main(void) {
  if (atomic_load(&g_bHlMainRunning)) { (void)g_idle_add(af__hl_drain_idle, NULL); return; }
  af_plat_drain_main_queue();
}

static gboolean af__hl_quit_idle(gpointer pvData) {
  (void)pvData;
  if (NULL != g_pHlLoop) { g_main_loop_quit(g_pHlLoop); }
  return G_SOURCE_REMOVE;
}

static void af__hl_request_quit(void) {
  if (atomic_exchange(&g_bHlTerminating, DM_TRUE)) { return; }
  atomic_store(&g_bAfQuitRequested, DM_TRUE);
  if (atomic_load(&g_bHlCoreRunning)) { (void)af_rt_post_async(AF_LINK_QUIT, NULL, 0u); return; }
  if (atomic_load(&g_bHlMainRunning)) { (void)g_idle_add(af__hl_quit_idle, NULL); }
}

static gboolean af__hl_on_sig(gpointer pvData) { (void)pvData; af__hl_request_quit(); return G_SOURCE_REMOVE; }

static void *af__hl_core_thread(void *pvArg) {
  const af__hl_core_arg_st *pstA = (const af__hl_core_arg_st *)pvArg;
  const af_shell_run_cfg_st *pstC = (NULL != pstA) ? pstA->pstCfg : NULL;
  if ((NULL != pstC) && (NULL != pstC->pstDmCfg)) {
    g_iHlDmExit = af_rt_run(pstC->pstDmCfg, pstC->pastMods, pstC->uiModCount);
    g_iHlDmLastErr = af_rt_last_err();
  } else {
    g_iHlDmExit = 1;
    g_iHlDmLastErr = DM_INVALID;
  }
  atomic_store(&g_bHlCoreRunning, DM_FALSE);
  (void)g_idle_add(af__hl_quit_idle, NULL);
  return NULL;
}

int af_shell_run_app(dm_in const af_shell_run_cfg_st *pstCfg) {
  af_plat_ui_hooks_st stHooks;
  af__hl_core_arg_st stArg;
  guint uSigInt = 0u, uSigTerm = 0u;
  if ((NULL == pstCfg) || (NULL == pstCfg->pstDmCfg)) { return 1; }
  atomic_store(&g_u32HlWinMask, 0u);
  atomic_store(&g_bAfQuitting, DM_FALSE);
  atomic_store(&g_bAfQuitRequested, DM_FALSE);
  atomic_store(&g_bHlTerminating, DM_FALSE);
  g_iHlDmExit = 0; g_iHlDmLastErr = 0;
  g_pHlLoop = g_main_loop_new(NULL, FALSE);
  if (NULL == g_pHlLoop) { return 1; }
  atomic_store(&g_bHlMainRunning, DM_TRUE);
  memset(&stHooks, 0, sizeof(stHooks));
  stHooks.pfWakeMain = af__hl_wake_main;
  af_plat_set_ui_hooks(&stHooks);
  uSigInt = g_unix_signal_add(SIGINT, af__hl_on_sig, NULL);
  uSigTerm = g_unix_signal_add(SIGTERM, af__hl_on_sig, NULL);
  stArg.pstCfg = pstCfg;
  atomic_store(&g_bHlCoreRunning, DM_TRUE);
  if (0 != pthread_create(&g_tHlCoreTid, NULL, af__hl_core_thread, &stArg)) {
    atomic_store(&g_bHlCoreRunning, DM_FALSE); g_iHlDmExit = 1;
  } else {
    g_main_loop_run(g_pHlLoop); (void)pthread_join(g_tHlCoreTid, NULL);
  }
  if (0u != uSigInt) { (void)g_source_remove(uSigInt); }
  if (0u != uSigTerm) { (void)g_source_remove(uSigTerm); }
  atomic_store(&g_bHlMainRunning, DM_FALSE);
  af_plat_set_ui_hooks(NULL); af_plat_drain_main_queue();
  g_main_loop_unref(g_pHlLoop); g_pHlLoop = NULL;
  if ((0 != g_iHlDmExit) && (DM_BUSY == g_iHlDmLastErr)) {
    if (NULL != pstCfg->pfOnWakeExisting) { pstCfg->pfOnWakeExisting(); }
    return 0;
  }
  return g_iHlDmExit;
}

void af_shell_menu_init(void) {}
void af_shell_menu_update(dm_in const af_menu_snap_st *pstSnap) { (void)pstSnap; }
void af_shell_menu_destroy(void) {}
void af_shell_menu_trigger_quit(void) { af__hl_request_quit(); }
void af_shell_menu_refresh_lang(void) {}
bool_t af_shell_lang_is_zh(void) { return (0 == strcmp(g_acHlLang, "en")) ? DM_FALSE : DM_TRUE; }
void af_shell_lang_set(dm_in const char *pcLang) {
  (void)snprintf(g_acHlLang, sizeof(g_acHlLang), "%s", (NULL != pcLang) ? pcLang : "");
}

void af_shell_win_set_html_path(dm_in const char *pcPath) { (void)pcPath; }
void af_shell_win_show(dm_in bool_t bShow) { (void)bShow; }
void af_shell_win_push(dm_in const char *pcViewJson) { (void)pcViewJson; }
void af_shell_win_destroy(void) {}
bool_t af_shell_win_is_visible(void) { return DM_FALSE; }
void af_shell_win_refresh_lang(void) {}

void af_shell_arrange_set_html_path(dm_in const char *pcPath) { (void)pcPath; }
void af_shell_arrange_show(dm_in bool_t bShow) { (void)bShow; }
void af_shell_arrange_push_json(dm_in const char *pcJson) { (void)pcJson; }
void af_shell_arrange_push(dm_in const char *pcLayoutJson) { (void)pcLayoutJson; }
void af_shell_arrange_teardown(void) {}
void af_shell_arrange_destroy(void) {}
bool_t af_shell_arrange_is_visible(void) { return DM_FALSE; }
void af_shell_arrange_refresh_lang(void) {}
