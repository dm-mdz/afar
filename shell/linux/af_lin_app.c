/**
 ******************************************************************************
 * @file    af_lin_app.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Linux 桌面壳层主循环（GTK4 / 无头自动降级）、T_core 托管与 UI/剪贴板钩子注入实现。
 ******************************************************************************
 */

#include "base/af_rt.h"
#include "af_modules.h"
#include "af_ui_ipc.h"
#include "plat/af_plat.h"
#include "af_lin_shell_int.h"

#include <glib-unix.h>
#include <gtk/gtk.h>

#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef struct af__lin_clip_req
{
  pthread_mutex_t stMtx;
  pthread_cond_t stCond;
  uint8 *pu8Png;
  uint32 u32Len;
  int iRc;
  bool_t bDone;
  bool_t bAbandoned;
} af__lin_clip_req_st;

typedef struct af__lin_core_arg
{
  const af_shell_run_cfg_st *pstCfg;
} af__lin_core_arg_st;

static GMainLoop *g_pMainLoop = NULL;
static pthread_t g_tMainTid;
static pthread_t g_tCoreTid;
static _Atomic bool_t g_bMainRunning = DM_FALSE;
static _Atomic bool_t g_bCoreRunning = DM_FALSE;
static _Atomic bool_t g_bTerminating = DM_FALSE;
static _Atomic bool_t g_bHeadless = DM_TRUE;
static _Atomic uint32 g_u32WinMask = 0u;
static int g_iDmExit = 0;
static int g_iDmLastErr = 0;

/* ============================ Mac/Win 壳兼容符号 ============================ */

static void af__lin_parse_ver3(dm_in const char *pcVer, dm_out int aiOut[3])
{
  aiOut[0] = 0;
  aiOut[1] = 0;
  aiOut[2] = 0;
  if (NULL == pcVer)
  {
    return;
  }
  if (('v' == pcVer[0]) || ('V' == pcVer[0]))
  {
    pcVer++;
  }
  (void)sscanf(pcVer, "%d.%d.%d", &aiOut[0], &aiOut[1], &aiOut[2]);
}

bool_t af_shell_ver_newer(dm_in const char *pcNewVer, dm_in const char *pcCurVer)
{
  int aiNew[3];
  int aiCur[3];
  int i = 0;

  af__lin_parse_ver3(pcNewVer, aiNew);
  af__lin_parse_ver3(pcCurVer, aiCur);
  for (i = 0; i < 3; i++)
  {
    if (aiNew[i] != aiCur[i])
    {
      return (aiNew[i] > aiCur[i]) ? DM_TRUE : DM_FALSE;
    }
  }
  return DM_FALSE;
}

bool_t af_shell_in_applications(dm_in const char *pcAppPath)
{
  (void)pcAppPath;
  return DM_FALSE;
}

bool_t af_shell_find_app_bundle(dm_in const char *pcExePath, dm_out char *pcAppOut,
                                dm_in size_t uCap)
{
  (void)pcExePath;
  if ((NULL != pcAppOut) && (uCap > 0u))
  {
    pcAppOut[0] = '\0';
  }
  return DM_FALSE;
}

af_bundle_action_et af_shell_launch_bundle_ex(dm_in const char *pcAppPath,
                                              dm_in const char *pcExePath,
                                              dm_in const char *pcNewVer,
                                              dm_in const af_bundle_ops_st *pstOps,
                                              dm_io void *pvCtx)
{
  (void)pcAppPath;
  (void)pcExePath;
  (void)pcNewVer;
  (void)pstOps;
  (void)pvCtx;
  return AF_BUNDLE_ACT_NONE;
}

af_bundle_action_et af_shell_launch_bundle(dm_in const char *pcAppPath, dm_in const char *pcExePath,
                                           dm_in const char *pcNewVer,
                                           dm_in const af_bundle_launch_cb_st *pstCb)
{
  (void)pcAppPath;
  (void)pcExePath;
  (void)pcNewVer;
  (void)pstCb;
  return AF_BUNDLE_ACT_NONE;
}

void af_shell_policy_set_win(dm_in uint32 u32WinBit, dm_in bool_t bVisible)
{
  if (0u == u32WinBit)
  {
    return;
  }
  if (bVisible)
  {
    (void)atomic_fetch_or(&g_u32WinMask, u32WinBit);
  }
  else
  {
    (void)atomic_fetch_and(&g_u32WinMask, ~u32WinBit);
  }
}

uint32 af_shell_policy_visible_mask(void)
{
  return atomic_load(&g_u32WinMask);
}

bool_t af_shell_policy_is_regular(void)
{
  return (0u != atomic_load(&g_u32WinMask)) ? DM_TRUE : DM_FALSE;
}

/* ============================ 主线程调度、剪贴板与退出 ============================ */

bool_t af_lin_app_is_headless(void)
{
  return atomic_load(&g_bHeadless);
}

static gboolean af__lin_drain_idle(gpointer pvData)
{
  (void)pvData;
  af_plat_drain_main_queue();
  return G_SOURCE_REMOVE;
}

void af_lin_app_wake_main(void)
{
  if (atomic_load(&g_bMainRunning))
  {
    (void)g_idle_add(af__lin_drain_idle, NULL);
    return;
  }
  af_plat_drain_main_queue();
}

static gboolean af__lin_quit_loop_idle(gpointer pvData)
{
  (void)pvData;
  if (NULL != g_pMainLoop)
  {
    g_main_loop_quit(g_pMainLoop);
  }
  return G_SOURCE_REMOVE;
}

static void af__lin_quit_viewer(void)
{
  char acDataDir[AF_PATH_MAX];
  char acResp[128];
  af_rt_ipc_req_st stReq;

  memset(acDataDir, 0, sizeof(acDataDir));
  if (DM_SUCCESS != af_plat_default_data_dir(acDataDir, sizeof(acDataDir))) { return; }
  memset(&stReq, 0, sizeof(stReq));
  stReq.pcDataDir = acDataDir;
  stReq.pcIpcName = "viewer";
  stReq.pcIface = "viewer.quit";
  stReq.u16OpID = AF_IPC_OP_VIEWER_QUIT;
  stReq.pcJsonBody = "{}";
  stReq.u32TimeoutMs = 300u;
  (void)af_rt_ipc_call(&stReq, acResp, sizeof(acResp));
}

void af_lin_app_request_quit(void)
{
  if (atomic_exchange(&g_bTerminating, DM_TRUE))
  {
    return;
  }
  atomic_store(&g_bAfQuitRequested, DM_TRUE);
  af__lin_quit_viewer();
  if (atomic_load(&g_bCoreRunning))
  {
    (void)af_rt_post_async(AF_LINK_QUIT, NULL, 0u);
    return;
  }
  if (atomic_load(&g_bMainRunning))
  {
    (void)g_idle_add(af__lin_quit_loop_idle, NULL);
  }
}

static bool_t af__lin_app_has_focused_window(void)
{
  GListModel *pWins = gtk_window_get_toplevels();
  guint uCnt = 0u;
  guint i = 0u;

  if (NULL == pWins)
  {
    return DM_FALSE;
  }
  uCnt = g_list_model_get_n_items(pWins);
  for (i = 0u; i < uCnt; i++)
  {
    GtkWindow *pW = (GtkWindow *)g_list_model_get_item(pWins, i);
    bool_t bFocused = DM_FALSE;
    if (NULL != pW)
    {
      bFocused = (gtk_widget_get_visible(GTK_WIDGET(pW)) && gtk_window_is_active(pW))
                     ? DM_TRUE
                     : DM_FALSE;
      g_object_unref(pW);
      if (bFocused)
      {
        return DM_TRUE;
      }
    }
  }
  return DM_FALSE;
}

static bool_t af__lin_disp_is_wayland(dm_in GdkDisplay *pDisp)
{
  const char *pcType = (NULL != pDisp) ? G_OBJECT_TYPE_NAME(pDisp) : NULL;

  if ((NULL != pcType) && (NULL != strstr(pcType, "Wayland")))
  {
    return DM_TRUE;
  }
  return (NULL != getenv("WAYLAND_DISPLAY")) ? DM_TRUE : DM_FALSE;
}

static int af__lin_clip_write_on_main(dm_in const uint8 *pu8Png, dm_in uint32 u32Len)
{
  GdkDisplay *pDisp = gdk_display_get_default();
  GdkClipboard *pClip = NULL;
  GBytes *pBytes = NULL;
  GdkContentProvider *pProv = NULL;
  gboolean bOk = FALSE;

  if ((NULL == pDisp) || af_plat_is_secure_input())
  {
    return DM_UNSUPPORTED;
  }
  /* Wayland 无焦点后台态下 wl_data_device.set_selection 不会更新全局剪贴板，交由 wl-copy 优先处理 */
  if (af__lin_disp_is_wayland(pDisp) && (!af__lin_app_has_focused_window()))
  {
    return DM_UNSUPPORTED;
  }
  pClip = gdk_display_get_clipboard(pDisp);
  if (NULL == pClip)
  {
    return DM_UNSUPPORTED;
  }
  pBytes = g_bytes_new(pu8Png, (gsize)u32Len);
  if (NULL == pBytes)
  {
    return DM_ALLOC;
  }
  pProv = gdk_content_provider_new_for_bytes("image/png", pBytes);
  g_bytes_unref(pBytes);
  if (NULL == pProv)
  {
    return DM_ALLOC;
  }
  bOk = gdk_clipboard_set_content(pClip, pProv);
  g_object_unref(pProv);
  return bOk ? DM_SUCCESS : DM_FAILD;
}

static void af__lin_clip_req_free(dm_io af__lin_clip_req_st *pstReq)
{
  if (NULL == pstReq)
  {
    return;
  }
  (void)pthread_cond_destroy(&pstReq->stCond);
  (void)pthread_mutex_destroy(&pstReq->stMtx);
  g_free(pstReq);
}

static gboolean af__lin_clip_idle(gpointer pvData)
{
  af__lin_clip_req_st *pstReq = (af__lin_clip_req_st *)pvData;
  bool_t bFreeHere = DM_FALSE;
  int iRc = DM_UNSUPPORTED;

  if (NULL == pstReq)
  {
    return G_SOURCE_REMOVE;
  }
  (void)pthread_mutex_lock(&pstReq->stMtx);
  bFreeHere = pstReq->bAbandoned;
  (void)pthread_mutex_unlock(&pstReq->stMtx);
  if (bFreeHere)
  {
    af__lin_clip_req_free(pstReq);
    return G_SOURCE_REMOVE;
  }
  iRc = af__lin_clip_write_on_main(pstReq->pu8Png, pstReq->u32Len);
  (void)pthread_mutex_lock(&pstReq->stMtx);
  pstReq->iRc = iRc;
  pstReq->bDone = DM_TRUE;
  bFreeHere = pstReq->bAbandoned;
  if (!bFreeHere)
  {
    (void)pthread_cond_signal(&pstReq->stCond);
  }
  (void)pthread_mutex_unlock(&pstReq->stMtx);
  if (bFreeHere)
  {
    af__lin_clip_req_free(pstReq);
  }
  return G_SOURCE_REMOVE;
}

int af_lin_app_clip_set_png(dm_in const uint8 *pu8Png, dm_in uint32 u32Len)
{
  af__lin_clip_req_st *pstReq = NULL;
  struct timespec stTs;
  bool_t bFreeHere = DM_FALSE;
  int iRc = DM_TIMEOUT;

  if ((NULL == pu8Png) || (0u == u32Len) || (u32Len > (32u * 1024u * 1024u)))
  {
    return DM_INVALID;
  }
  if (atomic_load(&g_bHeadless) || (!atomic_load(&g_bMainRunning)))
  {
    return DM_UNSUPPORTED;
  }
  if (pthread_equal(pthread_self(), g_tMainTid))
  {
    return af__lin_clip_write_on_main(pu8Png, u32Len);
  }
  pstReq = (af__lin_clip_req_st *)g_try_malloc0(sizeof(*pstReq) + (size_t)u32Len);
  if (NULL == pstReq)
  {
    return DM_ALLOC;
  }
  (void)pthread_mutex_init(&pstReq->stMtx, NULL);
  (void)pthread_cond_init(&pstReq->stCond, NULL);
  pstReq->pu8Png = (uint8 *)(pstReq + 1);
  memcpy(pstReq->pu8Png, pu8Png, (size_t)u32Len);
  pstReq->u32Len = u32Len;
  pstReq->iRc = DM_TIMEOUT;
  pstReq->bDone = DM_FALSE;
  pstReq->bAbandoned = DM_FALSE;
  if (0u == g_idle_add(af__lin_clip_idle, pstReq))
  {
    af__lin_clip_req_free(pstReq);
    return DM_ALLOC;
  }
  (void)clock_gettime(CLOCK_REALTIME, &stTs);
  stTs.tv_sec += 3;
  (void)pthread_mutex_lock(&pstReq->stMtx);
  while (!pstReq->bDone)
  {
    if (0 != pthread_cond_timedwait(&pstReq->stCond, &pstReq->stMtx, &stTs))
    {
      break;
    }
  }
  if (pstReq->bDone)
  {
    iRc = pstReq->iRc;
    bFreeHere = DM_TRUE;
  }
  else
  {
    pstReq->bAbandoned = DM_TRUE;
    iRc = DM_TIMEOUT;
  }
  (void)pthread_mutex_unlock(&pstReq->stMtx);
  if (bFreeHere)
  {
    af__lin_clip_req_free(pstReq);
  }
  return iRc;
}

void af_lin_shell_post_action(dm_in af_menu_act_et eAct, dm_in bool_t bVal, dm_in uint32 u32Val)
{
  af_ui_action_msg_st stMsg;

  memset(&stMsg, 0, sizeof(stMsg));
  stMsg.eAct = eAct;
  stMsg.bVal = bVal;
  stMsg.u32Val = u32Val;
  (void)af_rt_post_async(AF_LINK_UI_ACTION, &stMsg, (uint32)sizeof(stMsg));
}

/* ============================ T_core 托管与主循环入口 ============================ */

static gboolean af__lin_on_unix_sig(gpointer pvData)
{
  (void)pvData;
  af_lin_app_request_quit();
  return G_SOURCE_REMOVE;
}

static void *af__lin_core_thread(void *pvArg)
{
  const af__lin_core_arg_st *pstA = (const af__lin_core_arg_st *)pvArg;
  const af_shell_run_cfg_st *pstC = (NULL != pstA) ? pstA->pstCfg : NULL;

  if ((NULL != pstC) && (NULL != pstC->pstDmCfg))
  {
    g_iDmExit = af_rt_run(pstC->pstDmCfg, pstC->pastMods, pstC->uiModCount);
    g_iDmLastErr = af_rt_last_err();
  }
  else
  {
    g_iDmExit = 1;
    g_iDmLastErr = DM_INVALID;
  }
  atomic_store(&g_bCoreRunning, DM_FALSE);
  (void)g_idle_add(af__lin_quit_loop_idle, NULL);
  return NULL;
}

static bool_t af__lin_detect_headless(dm_in bool_t bNoMenubar)
{
  const char *pcWayland = getenv("WAYLAND_DISPLAY");
  const char *pcDisplay = getenv("DISPLAY");
  bool_t bHasDisp = (((NULL != pcWayland) && ('\0' != pcWayland[0])) ||
                     ((NULL != pcDisplay) && ('\0' != pcDisplay[0])))
                        ? DM_TRUE
                        : DM_FALSE;

  if (bNoMenubar || (!bHasDisp))
  {
    return DM_TRUE;
  }
  if (!gtk_init_check())
  {
    return DM_TRUE;
  }
  return DM_FALSE;
}

static void af__lin_cleanup_app(dm_in guint uSigIntId, dm_in guint uSigTermId)
{
  if (0u != uSigIntId)
  {
    (void)g_source_remove(uSigIntId);
  }
  if (0u != uSigTermId)
  {
    (void)g_source_remove(uSigTermId);
  }
  atomic_store(&g_bMainRunning, DM_FALSE);
  af_plat_set_clip_hook(NULL);
  af_plat_set_ui_hooks(NULL);
  af_plat_drain_main_queue();
  af_shell_arrange_destroy();
  af_shell_win_destroy();
  af_shell_menu_destroy();
  af_plat_drain_main_queue();
  if (NULL != g_pMainLoop)
  {
    g_main_loop_unref(g_pMainLoop);
    g_pMainLoop = NULL;
  }
}

bool_t af_lin_shell_autostart_enabled(void)
{
  const char *pcOv = getenv("AFAR_SYSTEMD_UNIT_DIR");
  const char *pcXdg = getenv("XDG_CONFIG_HOME");
  const char *pcHome = getenv("HOME");
  char acBase[AF_PATH_MAX];
  char acLink[AF_PATH_MAX];

  if ((NULL != pcOv) && ('\0' != pcOv[0])) { snprintf(acBase, sizeof(acBase), "%s", pcOv); }
  else if ((NULL != pcXdg) && ('\0' != pcXdg[0]))
  {
    snprintf(acBase, sizeof(acBase), "%s/systemd/user", pcXdg);
  }
  else if ((NULL != pcHome) && ('\0' != pcHome[0]))
  {
    snprintf(acBase, sizeof(acBase), "%s/.config/systemd/user", pcHome);
  }
  else { return DM_FALSE; }
  snprintf(acLink, sizeof(acLink), "%s/graphical-session.target.wants/afar-agent.service", acBase);
  if (0 == access(acLink, F_OK)) { return DM_TRUE; }
  snprintf(acLink, sizeof(acLink), "%s/default.target.wants/afar-agent.service", acBase);
  return (0 == access(acLink, F_OK)) ? DM_TRUE : DM_FALSE;
}

bool_t af_lin_shell_find_ui_file(dm_in const char *pcOverride, dm_in const char *pcName,
                                 dm_out char *pcOut, dm_in size_t uCap)
{
  char acExe[AF_PATH_MAX];
  char *pcSlash = NULL;

  if ((NULL == pcName) || ('\0' == pcName[0]) || (NULL == pcOut) || (0u == uCap))
  {
    return DM_FALSE;
  }
  if ((NULL != pcOverride) && ('\0' != pcOverride[0]) && (0 == access(pcOverride, R_OK)))
  {
    snprintf(pcOut, uCap, "%s", pcOverride);
    return DM_TRUE;
  }
  snprintf(pcOut, uCap, "/usr/share/afar-agent/ui/%s", pcName);
  if (0 == access(pcOut, R_OK)) { return DM_TRUE; }
  snprintf(pcOut, uCap, "shell/ui/%s", pcName);
  if (0 == access(pcOut, R_OK)) { return DM_TRUE; }
  if (DM_SUCCESS == af_plat_exe_path(acExe, sizeof(acExe)))
  {
    pcSlash = strrchr(acExe, '/');
    if (NULL != pcSlash)
    {
      *pcSlash = '\0';
      snprintf(pcOut, uCap, "%s/../../shell/ui/%s", acExe, pcName);
      if (0 == access(pcOut, R_OK)) { return DM_TRUE; }
      snprintf(pcOut, uCap, "%s/../share/afar-agent/ui/%s", acExe, pcName);
      if (0 == access(pcOut, R_OK)) { return DM_TRUE; }
    }
  }
  pcOut[0] = '\0';
  return DM_FALSE;
}

int af_shell_run_app(dm_in const af_shell_run_cfg_st *pstCfg)
{
  af_plat_ui_hooks_st stHooks;
  af__lin_core_arg_st stCoreArg;
  guint uSigIntId = 0u;
  guint uSigTermId = 0u;
  bool_t bHeadless = DM_TRUE;

  if ((NULL == pstCfg) || (NULL == pstCfg->pstDmCfg))
  {
    return 1;
  }
  atomic_store(&g_u32WinMask, 0u);
  atomic_store(&g_bAfQuitting, DM_FALSE);
  atomic_store(&g_bAfQuitRequested, DM_FALSE);
  atomic_store(&g_bTerminating, DM_FALSE);
  g_iDmExit = 0;
  g_iDmLastErr = 0;

  bHeadless = af__lin_detect_headless(pstCfg->bNoMenubar);
  atomic_store(&g_bHeadless, bHeadless);

  g_pMainLoop = g_main_loop_new(NULL, FALSE);
  if (NULL == g_pMainLoop)
  {
    return 1;
  }
  g_tMainTid = pthread_self();
  atomic_store(&g_bMainRunning, DM_TRUE);

  memset(&stHooks, 0, sizeof(stHooks));
  stHooks.pfWakeMain = af_lin_app_wake_main;
  stHooks.pfTrayNotify = af_lin_tray_notify;
  stHooks.pfWebViewClose = af_lin_win_force_close;
  af_plat_set_ui_hooks(&stHooks);
  if (!bHeadless)
  {
    af_plat_set_clip_hook(af_lin_app_clip_set_png);
    af_shell_menu_init();
  }
  uSigIntId = g_unix_signal_add(SIGINT, af__lin_on_unix_sig, NULL);
  uSigTermId = g_unix_signal_add(SIGTERM, af__lin_on_unix_sig, NULL);

  stCoreArg.pstCfg = pstCfg;
  atomic_store(&g_bCoreRunning, DM_TRUE);
  if (0 != pthread_create(&g_tCoreTid, NULL, af__lin_core_thread, &stCoreArg))
  {
    atomic_store(&g_bCoreRunning, DM_FALSE);
    af__lin_cleanup_app(uSigIntId, uSigTermId);
    return 1;
  }
  g_main_loop_run(g_pMainLoop);
  (void)pthread_join(g_tCoreTid, NULL);
  af__lin_cleanup_app(uSigIntId, uSigTermId);

  if ((0 != g_iDmExit) && (DM_BUSY == g_iDmLastErr))
  {
    if (NULL != pstCfg->pfOnWakeExisting)
    {
      pstCfg->pfOnWakeExisting();
    }
    return 0;
  }
  return g_iDmExit;
}
