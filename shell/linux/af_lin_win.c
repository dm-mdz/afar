/**
 ******************************************************************************
 * @file    af_lin_win.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Linux GTK4 + WebKitGTK 6.0 状态与配对窗（含隐藏 30s 释放 WebProcess）实现。
 ******************************************************************************
 */

#include <dm/link.h>
#include <dm/module.h>
#include "af_modules.h"
#include "af_store.h"
#include "af_ui_ipc.h"
#include "plat/af_plat.h"
#include "af_lin_shell_int.h"

#include <gtk/gtk.h>
#include <webkit/webkit.h>

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define AF_WIN_HIDE_RELEASE_SEC 30u
#define AF_WIN_PROBE_TTL_US     5000000LL

typedef struct af__win_probe_cache
{
  bool_t bValid;
  gint64 i64ProbeUs;
  bool_t bLocked;
  bool_t bAudioOk;
  bool_t bHevc444;
} af__win_probe_cache_st;

static GtkWidget *g_pWin = NULL;
static WebKitWebView *g_pWebView = NULL;
static gchar *g_pcLastJson = NULL;
static char g_acHtmlOverride[AF_PATH_MAX];
static _Atomic bool_t g_bWinVisible = DM_FALSE;
static bool_t g_bWebLoaded = DM_FALSE;
static uint64 g_u64HideGen = 0ULL;
static guint g_uReleaseTmr = 0u;
static af__win_probe_cache_st g_stProbeCache;

/* ============================ 路径、IP 与自启辅助 ============================ */

static void af__win_collect_ips(dm_out char *pcOut, dm_in size_t uCap)
{
  struct ifaddrs *pstIfa = NULL;
  struct ifaddrs *pstCur = NULL;
  uint32 u32Cnt = 0u;
  size_t uOff = 0u;

  pcOut[0] = '\0';
  if (0 != getifaddrs(&pstIfa))
  {
    snprintf(pcOut, uCap, "127.0.0.1");
    return;
  }
  for (pstCur = pstIfa; (NULL != pstCur) && (u32Cnt < 4u); pstCur = pstCur->ifa_next)
  {
    char acIp[INET_ADDRSTRLEN];
    const struct sockaddr_in *pstIn = NULL;

    if ((NULL == pstCur->ifa_addr) || (AF_INET != pstCur->ifa_addr->sa_family))
    {
      continue;
    }
    if ((0u == (pstCur->ifa_flags & IFF_UP)) || (0u != (pstCur->ifa_flags & IFF_LOOPBACK)))
    {
      continue;
    }
    pstIn = (const struct sockaddr_in *)(const void *)pstCur->ifa_addr;
    if (NULL == inet_ntop(AF_INET, &pstIn->sin_addr, acIp, sizeof(acIp)))
    {
      continue;
    }
    if (u32Cnt > 0u)
    {
      uOff += (size_t)snprintf(pcOut + uOff, (uOff < uCap) ? (uCap - uOff) : 0u, ", ");
    }
    uOff += (size_t)snprintf(pcOut + uOff, (uOff < uCap) ? (uCap - uOff) : 0u, "%s", acIp);
    u32Cnt++;
  }
  freeifaddrs(pstIfa);
  if (0u == u32Cnt)
  {
    snprintf(pcOut, uCap, "127.0.0.1");
  }
}

/* ============================ JS 桥接与窗口生命周期 ============================ */

static void af__win_eval_js(dm_in const char *pcJs)
{
  if ((NULL == g_pWebView) || (!g_bWebLoaded) || (NULL == pcJs))
  {
    return;
  }
  webkit_web_view_evaluate_javascript(g_pWebView, pcJs, -1, NULL, NULL, NULL, NULL, NULL);
}

static void af__win_eval_lang(void)
{
  const char *pcLang = af_shell_lang_is_zh() ? "zh" : "en";
  gchar *pcJs = g_strdup_printf(
      "window.afar && window.afar.setLang && window.afar.setLang('%s');", pcLang);

  if (NULL != pcJs)
  {
    af__win_eval_js(pcJs);
    g_free(pcJs);
  }
}

static void af__win_refresh_probe_cache(dm_in bool_t bForce)
{
  gint64 i64Now = g_get_monotonic_time();

  if ((!bForce) && g_stProbeCache.bValid &&
      ((i64Now - g_stProbeCache.i64ProbeUs) < AF_WIN_PROBE_TTL_US))
  {
    return;
  }
  g_stProbeCache.bLocked = af_plat_is_secure_input();
  g_stProbeCache.bAudioOk = af_plat_audio_is_available();
  g_stProbeCache.bHevc444 = af_plat_hevc444_supported();
  g_stProbeCache.i64ProbeUs = i64Now;
  g_stProbeCache.bValid = DM_TRUE;
}

static void af__win_eval_linux_info(dm_in bool_t bForceProbe)
{
  char acIps[256];
  af_menu_snap_st stSnap;
  const af_config_st *pstCfg = af_store_cfg();
  uint16 u16Port = ((NULL != pstCfg) && (0u != pstCfg->u16Port)) ? pstCfg->u16Port : AF_DEFAULT_PORT;
  bool_t bPermOk = DM_TRUE;
  gchar *pcJs = NULL;

  if ((NULL == g_pWebView) || (!g_bWebLoaded))
  {
    return;
  }
  af__win_refresh_probe_cache(bForceProbe);
  bPermOk = g_stProbeCache.bLocked ? DM_FALSE : DM_TRUE;
  af__win_collect_ips(acIps, sizeof(acIps));
  af_lin_tray_get_snap(&stSnap);
  pcJs = g_strdup_printf(
      "window.afar && window.afar.setLinuxInfo && window.afar.setLinuxInfo({"
      "\"ips\":\"%s\",\"port\":%u,\"perm_sc\":%s,\"perm_ax\":%s,"
      "\"locked\":%s,\"audio_ok\":%s,\"hevc444\":%s,\"autostart\":%s,\"showing\":%s});",
      acIps, (unsigned)u16Port, bPermOk ? "true" : "false", bPermOk ? "true" : "false",
      g_stProbeCache.bLocked ? "true" : "false", g_stProbeCache.bAudioOk ? "true" : "false",
      g_stProbeCache.bHevc444 ? "true" : "false",
      af_lin_shell_autostart_enabled() ? "true" : "false",
      stSnap.bShowing ? "true" : "false");
  if (NULL != pcJs)
  {
    af__win_eval_js(pcJs);
    g_free(pcJs);
  }
}

static void af__win_eval_view(dm_in const char *pcJson)
{
  gchar *pcJs = NULL;

  if ((NULL == g_pWebView) || (!g_bWebLoaded) || (NULL == pcJson))
  {
    return;
  }
  pcJs = g_strdup_printf("window.afar && window.afar.update && window.afar.update(%s);", pcJson);
  if (NULL != pcJs)
  {
    af__win_eval_js(pcJs);
    g_free(pcJs);
  }
  af__win_eval_linux_info(DM_FALSE);
}

static void af__win_cancel_release_tmr(void)
{
  if (0u != g_uReleaseTmr)
  {
    (void)g_source_remove(g_uReleaseTmr);
    g_uReleaseTmr = 0u;
  }
}

static void af__win_release_widgets(void)
{
  af__win_cancel_release_tmr();
  g_bWebLoaded = DM_FALSE;
  if (NULL != g_pWebView)
  {
    WebKitUserContentManager *pUcm = webkit_web_view_get_user_content_manager(g_pWebView);
    if (NULL != pUcm)
    {
      webkit_user_content_manager_unregister_script_message_handler(pUcm, "afar", NULL);
    }
    webkit_web_view_terminate_web_process(g_pWebView);
    g_pWebView = NULL;
  }
  if (NULL != g_pWin)
  {
    gtk_window_destroy(GTK_WINDOW(g_pWin));
    g_pWin = NULL;
  }
}

static gboolean af__win_on_release_timer(gpointer pvUser)
{
  uint64 u64Gen = (uint64)(uintptr_t)pvUser;

  g_uReleaseTmr = 0u;
  if ((!atomic_load(&g_bWinVisible)) && (g_u64HideGen == u64Gen))
  {
    af__win_release_widgets();
  }
  return G_SOURCE_REMOVE;
}

static void af__win_schedule_release(void)
{
  af__win_cancel_release_tmr();
  af_shell_policy_set_win(AF_SHELL_WIN_SETUP, DM_FALSE);
  g_u64HideGen++;
  g_uReleaseTmr = g_timeout_add_seconds(AF_WIN_HIDE_RELEASE_SEC, af__win_on_release_timer,
                                        (gpointer)(uintptr_t)g_u64HideGen);
}

static gboolean af__win_on_close_req(GtkWindow *pWin, gpointer pvUser)
{
  static const char acClose[] = "{\"cmd\":\"close\"}";

  (void)pvUser;
  atomic_store(&g_bWinVisible, DM_FALSE);
  gtk_widget_set_visible(GTK_WIDGET(pWin), FALSE);
  af__win_schedule_release();
  (void)dm_queue_post_async(AF_LINK_UI_SETUP_MSG, acClose, (uint32)(sizeof(acClose) - 1u));
  return TRUE;
}

static void af__win_on_load_changed(WebKitWebView *pView, WebKitLoadEvent eEv, gpointer pvUser)
{
  (void)pView;
  (void)pvUser;
  if (WEBKIT_LOAD_FINISHED == eEv)
  {
    g_bWebLoaded = DM_TRUE;
    af__win_eval_lang();
    if (NULL != g_pcLastJson)
    {
      g_stProbeCache.bValid = DM_FALSE;
      af__win_eval_view(g_pcLastJson);
    }
    else
    {
      af__win_eval_linux_info(DM_TRUE);
    }
  }
}

static void af__win_on_script_msg(WebKitUserContentManager *pUcm, JSCValue *pVal, gpointer pvUser)
{
  gchar *pcBody = NULL;

  (void)pUcm;
  (void)pvUser;
  if (NULL == pVal)
  {
    return;
  }
  pcBody = jsc_value_is_string(pVal) ? jsc_value_to_string(pVal) : jsc_value_to_json(pVal, 0u);
  if ((NULL == pcBody) || ('\0' == pcBody[0]))
  {
    g_free(pcBody);
    return;
  }
  if (NULL != strstr(pcBody, "\"cmd\":\"lang\""))
  {
    if (NULL != strstr(pcBody, "\"lang\":\"en\"")) { af_shell_lang_set("en"); }
    else if (NULL != strstr(pcBody, "\"lang\":\"zh\"")) { af_shell_lang_set("zh"); }
    else { af_shell_lang_set(""); }
  }
  else if (NULL != strstr(pcBody, "\"cmd\":\"open_arrange\""))
  {
    af_shell_arrange_show(DM_TRUE);
  }
  else if (NULL != strstr(pcBody, "\"cmd\":\"toggle_autostart\""))
  {
    char acVerb[16];
    char *apcArgv[1];
    snprintf(acVerb, sizeof(acVerb), "%s",
             af_lin_shell_autostart_enabled() ? "uninstall" : "install");
    apcArgv[0] = acVerb;
    (void)af_plat_service_cmd(1, apcArgv);
    af__win_eval_linux_info(DM_FALSE);
  }
  else if (NULL != strstr(pcBody, "\"cmd\":\"disconnect\""))
  {
    af_lin_shell_post_action(AF_MENU_DISCONNECT, DM_FALSE, 0u);
  }
  else
  {
    (void)dm_queue_post_async(AF_LINK_UI_SETUP_MSG, pcBody, (uint32)strlen(pcBody));
  }
  g_free(pcBody);
}

static void af__win_ensure_created(void)
{
  char acPath[AF_PATH_MAX];
  gchar *pcHtml = NULL;
  gsize uLen = 0u;
  WebKitUserContentManager *pUcm = NULL;

  if (NULL != g_pWin)
  {
    return;
  }
  g_pWin = gtk_window_new();
  gtk_window_set_title(GTK_WINDOW(g_pWin), af_shell_lang_is_zh() ? "设置 Afar" : "Set Up Afar");
  gtk_window_set_default_size(GTK_WINDOW(g_pWin), 520, 700);
  (void)g_signal_connect(g_pWin, "close-request", G_CALLBACK(af__win_on_close_req), NULL);

  g_pWebView = WEBKIT_WEB_VIEW(webkit_web_view_new());
  pUcm = webkit_web_view_get_user_content_manager(g_pWebView);
  (void)g_signal_connect(pUcm, "script-message-received::afar", G_CALLBACK(af__win_on_script_msg),
                         NULL);
  (void)webkit_user_content_manager_register_script_message_handler(pUcm, "afar", NULL);
  (void)g_signal_connect(g_pWebView, "load-changed", G_CALLBACK(af__win_on_load_changed), NULL);
  gtk_window_set_child(GTK_WINDOW(g_pWin), GTK_WIDGET(g_pWebView));
  g_bWebLoaded = DM_FALSE;

  if (af_lin_shell_find_ui_file(g_acHtmlOverride, "linux_setup.html", acPath, sizeof(acPath)) &&
      g_file_get_contents(acPath, &pcHtml, &uLen, NULL))
  {
    gchar *pcUri = g_filename_to_uri(acPath, NULL, NULL);
    webkit_web_view_load_html(g_pWebView, pcHtml, pcUri);
    g_free(pcUri);
    g_free(pcHtml);
  }
  else
  {
    webkit_web_view_load_html(g_pWebView, "<!doctype html><html><body>Afar Linux</body></html>",
                              NULL);
  }
}

/* ============================ 对外公开契约 ============================ */

static void af__win_show_on_main(dm_io void *pvCtx)
{
  bool_t bShow = (0u != (uintptr_t)pvCtx) ? DM_TRUE : DM_FALSE;

  if (af_lin_app_is_headless())
  {
    atomic_store(&g_bWinVisible, DM_FALSE);
    return;
  }
  if (bShow)
  {
    af__win_cancel_release_tmr();
    g_u64HideGen++;
    af__win_ensure_created();
    atomic_store(&g_bWinVisible, DM_TRUE);
    af_shell_policy_set_win(AF_SHELL_WIN_SETUP, DM_TRUE);
    gtk_window_present(GTK_WINDOW(g_pWin));
    if (g_bWebLoaded)
    {
      af__win_eval_lang();
      if (NULL != g_pcLastJson) { af__win_eval_view(g_pcLastJson); }
      else { af__win_eval_linux_info(DM_TRUE); }
    }
    return;
  }
  atomic_store(&g_bWinVisible, DM_FALSE);
  if (NULL != g_pWin)
  {
    gtk_widget_set_visible(g_pWin, FALSE);
  }
  af__win_schedule_release();
}

static void af__win_push_on_main(dm_io void *pvCtx)
{
  gchar *pcCopy = (gchar *)pvCtx;

  g_free(g_pcLastJson);
  g_pcLastJson = pcCopy;
  if ((!af_lin_app_is_headless()) && atomic_load(&g_bWinVisible))
  {
    af__win_eval_view(g_pcLastJson);
  }
}

static void af__win_refresh_lang_on_main(dm_io void *pvCtx)
{
  (void)pvCtx;
  if (NULL != g_pWin)
  {
    gtk_window_set_title(GTK_WINDOW(g_pWin), af_shell_lang_is_zh() ? "设置 Afar" : "Set Up Afar");
  }
  af__win_eval_lang();
}

static void af__win_destroy_on_main(dm_io void *pvCtx)
{
  (void)pvCtx;
  g_u64HideGen++;
  atomic_store(&g_bWinVisible, DM_FALSE);
  af_shell_policy_set_win(AF_SHELL_WIN_SETUP, DM_FALSE);
  af__win_release_widgets();
  g_free(g_pcLastJson);
  g_pcLastJson = NULL;
}

void af_shell_win_set_html_path(dm_in const char *pcPath)
{
  if (NULL == pcPath)
  {
    g_acHtmlOverride[0] = '\0';
    return;
  }
  snprintf(g_acHtmlOverride, sizeof(g_acHtmlOverride), "%s", pcPath);
}

void af_shell_win_show(dm_in bool_t bShow)
{
  if (af_lin_app_is_headless())
  {
    atomic_store(&g_bWinVisible, DM_FALSE);
    return;
  }
  af_plat_run_on_main(af__win_show_on_main, (void *)(uintptr_t)(bShow ? 1u : 0u));
}

void af_shell_win_push(dm_in const char *pcViewJson)
{
  gchar *pcCopy = NULL;

  if (NULL == pcViewJson)
  {
    return;
  }
  pcCopy = g_strdup(pcViewJson);
  if (NULL != pcCopy)
  {
    af_plat_run_on_main(af__win_push_on_main, pcCopy);
  }
}

void af_shell_win_destroy(void)
{
  af_plat_run_on_main(af__win_destroy_on_main, NULL);
}

bool_t af_shell_win_is_visible(void)
{
  return atomic_load(&g_bWinVisible);
}

void af_shell_win_refresh_lang(void)
{
  if (!af_lin_app_is_headless())
  {
    af_plat_run_on_main(af__win_refresh_lang_on_main, NULL);
  }
}

void af_lin_win_force_close(dm_io void *pvWebView)
{
  if (NULL != pvWebView)
  {
    webkit_web_view_terminate_web_process(WEBKIT_WEB_VIEW(pvWebView));
  }
}

void af_lin_win_on_lang_changed(void)
{
  af_shell_win_refresh_lang();
}
