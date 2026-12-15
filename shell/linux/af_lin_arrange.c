/**
 ******************************************************************************
 * @file    af_lin_arrange.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Linux GTK4 + WebKitGTK 6.0 屏幕排列窗（零修改复用 arrange.html，隐藏 30s 释放）。
 ******************************************************************************
 */

#include <dm/link.h>
#include <dm/module.h>
#include "af_modules.h"
#include "af_ui_ipc.h"
#include "plat/af_plat.h"
#include "af_lin_shell_int.h"

#include <gtk/gtk.h>
#include <webkit/webkit.h>

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define AF_ARR_HIDE_RELEASE_SEC 30u

static GtkWidget *g_pArrWin = NULL;
static WebKitWebView *g_pArrView = NULL;
static gchar *g_pcArrLastJson = NULL;
static char g_acArrHtmlOverride[AF_PATH_MAX];
static _Atomic bool_t g_bArrVisible = DM_FALSE;
static bool_t g_bArrLoaded = DM_FALSE;
static uint64 g_u64ArrHideGen = 0ULL;
static guint g_uArrReleaseTmr = 0u;

static void af__arr_post_cmd(dm_in const char *pcJson)
{
  if ((NULL == pcJson) || ('\0' == pcJson[0]))
  {
    return;
  }
  (void)dm_queue_post_async(AF_LINK_DISP_LAYOUT_MSG, pcJson, (uint32)strlen(pcJson));
}

static void af__arr_eval_js(dm_in const char *pcJs)
{
  if ((NULL == g_pArrView) || (!g_bArrLoaded) || (NULL == pcJs))
  {
    return;
  }
  webkit_web_view_evaluate_javascript(g_pArrView, pcJs, -1, NULL, NULL, NULL, NULL, NULL);
}

static void af__arr_eval_lang(void)
{
  const char *pcLang = af_shell_lang_is_zh() ? "zh" : "en";
  gchar *pcJs = g_strdup_printf(
      "window.__afarSetLang && window.__afarSetLang('%s');", pcLang);

  if (NULL != pcJs)
  {
    af__arr_eval_js(pcJs);
    g_free(pcJs);
  }
}

static void af__arr_eval_layout(dm_in const char *pcJson)
{
  gchar *pcJs = NULL;

  if ((NULL == g_pArrView) || (!g_bArrLoaded) || (NULL == pcJson))
  {
    return;
  }
  pcJs = g_strdup_printf("window.__afarOnLayout && window.__afarOnLayout(%s);", pcJson);
  if (NULL != pcJs)
  {
    af__arr_eval_js(pcJs);
    g_free(pcJs);
  }
}

static void af__arr_cancel_release_tmr(void)
{
  if (0u != g_uArrReleaseTmr)
  {
    (void)g_source_remove(g_uArrReleaseTmr);
    g_uArrReleaseTmr = 0u;
  }
}

static void af__arr_release_widgets(void)
{
  af__arr_cancel_release_tmr();
  g_bArrLoaded = DM_FALSE;
  if (NULL != g_pArrView)
  {
    WebKitUserContentManager *pUcm = webkit_web_view_get_user_content_manager(g_pArrView);
    if (NULL != pUcm)
    {
      webkit_user_content_manager_unregister_script_message_handler(pUcm, "afarArrange", NULL);
    }
    webkit_web_view_terminate_web_process(g_pArrView);
    g_pArrView = NULL;
  }
  if (NULL != g_pArrWin)
  {
    gtk_window_destroy(GTK_WINDOW(g_pArrWin));
    g_pArrWin = NULL;
  }
}

static gboolean af__arr_on_release_timer(gpointer pvUser)
{
  uint64 u64Gen = (uint64)(uintptr_t)pvUser;

  g_uArrReleaseTmr = 0u;
  if ((!atomic_load(&g_bArrVisible)) && (g_u64ArrHideGen == u64Gen))
  {
    af__arr_release_widgets();
  }
  return G_SOURCE_REMOVE;
}

static void af__arr_schedule_release(void)
{
  af__arr_cancel_release_tmr();
  af_shell_policy_set_win(AF_SHELL_WIN_ARRANGE, DM_FALSE);
  g_u64ArrHideGen++;
  g_uArrReleaseTmr = g_timeout_add_seconds(AF_ARR_HIDE_RELEASE_SEC, af__arr_on_release_timer,
                                           (gpointer)(uintptr_t)g_u64ArrHideGen);
}

static gboolean af__arr_on_close_req(GtkWindow *pWin, gpointer pvUser)
{
  (void)pvUser;
  atomic_store(&g_bArrVisible, DM_FALSE);
  gtk_widget_set_visible(GTK_WIDGET(pWin), FALSE);
  af__arr_schedule_release();
  af__arr_post_cmd("{\"cmd\":\"close\"}");
  return TRUE;
}

static void af__arr_on_load_changed(WebKitWebView *pView, WebKitLoadEvent eEv, gpointer pvUser)
{
  (void)pView;
  (void)pvUser;
  if (WEBKIT_LOAD_FINISHED == eEv)
  {
    g_bArrLoaded = DM_TRUE;
    af__arr_eval_lang();
    if (atomic_load(&g_bArrVisible) && (NULL != g_pcArrLastJson))
    {
      af__arr_eval_layout(g_pcArrLastJson);
    }
  }
}

static void af__arr_on_script_msg(WebKitUserContentManager *pUcm, JSCValue *pVal, gpointer pvUser)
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
  else
  {
    af__arr_post_cmd(pcBody);
  }
  g_free(pcBody);
}

static void af__arr_ensure_created(void)
{
  char acPath[AF_PATH_MAX];
  gchar *pcHtml = NULL;
  gsize uLen = 0u;
  WebKitUserContentManager *pUcm = NULL;

  if (NULL != g_pArrWin)
  {
    return;
  }
  g_pArrWin = gtk_window_new();
  gtk_window_set_title(GTK_WINDOW(g_pArrWin),
                       af_shell_lang_is_zh() ? "屏幕排列" : "Display Arrangement");
  gtk_window_set_default_size(GTK_WINDOW(g_pArrWin), 540, 500);
  (void)g_signal_connect(g_pArrWin, "close-request", G_CALLBACK(af__arr_on_close_req), NULL);

  g_pArrView = WEBKIT_WEB_VIEW(webkit_web_view_new());
  pUcm = webkit_web_view_get_user_content_manager(g_pArrView);
  (void)g_signal_connect(pUcm, "script-message-received::afarArrange",
                         G_CALLBACK(af__arr_on_script_msg), NULL);
  (void)webkit_user_content_manager_register_script_message_handler(pUcm, "afarArrange", NULL);
  (void)g_signal_connect(g_pArrView, "load-changed", G_CALLBACK(af__arr_on_load_changed), NULL);
  gtk_window_set_child(GTK_WINDOW(g_pArrWin), GTK_WIDGET(g_pArrView));
  g_bArrLoaded = DM_FALSE;

  if (af_lin_shell_find_ui_file(g_acArrHtmlOverride, "arrange.html", acPath, sizeof(acPath)) &&
      g_file_get_contents(acPath, &pcHtml, &uLen, NULL))
  {
    gchar *pcUri = g_filename_to_uri(acPath, NULL, NULL);
    webkit_web_view_load_html(g_pArrView, pcHtml, pcUri);
    g_free(pcUri);
    g_free(pcHtml);
  }
  else
  {
    webkit_web_view_load_html(g_pArrView, "<!doctype html><html><body></body></html>", NULL);
  }
}

/* ============================ 对外公开契约 ============================ */

static void af__arr_show_on_main(dm_io void *pvCtx)
{
  bool_t bShow = (0u != (uintptr_t)pvCtx) ? DM_TRUE : DM_FALSE;
  bool_t bWasVis = atomic_load(&g_bArrVisible);

  if (af_lin_app_is_headless())
  {
    atomic_store(&g_bArrVisible, DM_FALSE);
    return;
  }
  if (bShow)
  {
    af__arr_cancel_release_tmr();
    g_u64ArrHideGen++;
    af__arr_ensure_created();
    atomic_store(&g_bArrVisible, DM_TRUE);
    af_shell_policy_set_win(AF_SHELL_WIN_ARRANGE, DM_TRUE);
    gtk_window_present(GTK_WINDOW(g_pArrWin));
    af__arr_post_cmd("{\"cmd\":\"ready\"}");
    if (g_bArrLoaded)
    {
      af__arr_eval_lang();
      if (NULL != g_pcArrLastJson) { af__arr_eval_layout(g_pcArrLastJson); }
    }
    return;
  }
  atomic_store(&g_bArrVisible, DM_FALSE);
  if (NULL != g_pArrWin)
  {
    gtk_widget_set_visible(g_pArrWin, FALSE);
  }
  af__arr_schedule_release();
  if (bWasVis)
  {
    af__arr_post_cmd("{\"cmd\":\"close\"}");
  }
}

static void af__arr_push_on_main(dm_io void *pvCtx)
{
  gchar *pcCopy = (gchar *)pvCtx;

  g_free(g_pcArrLastJson);
  g_pcArrLastJson = pcCopy;
  if ((!af_lin_app_is_headless()) && atomic_load(&g_bArrVisible))
  {
    af__arr_eval_layout(g_pcArrLastJson);
  }
}

static void af__arr_refresh_lang_on_main(dm_io void *pvCtx)
{
  (void)pvCtx;
  if (NULL != g_pArrWin)
  {
    gtk_window_set_title(GTK_WINDOW(g_pArrWin),
                         af_shell_lang_is_zh() ? "屏幕排列" : "Display Arrangement");
  }
  af__arr_eval_lang();
}

static void af__arr_teardown_on_main(dm_io void *pvCtx)
{
  bool_t bWasVis = atomic_load(&g_bArrVisible);

  (void)pvCtx;
  g_u64ArrHideGen++;
  atomic_store(&g_bArrVisible, DM_FALSE);
  af_shell_policy_set_win(AF_SHELL_WIN_ARRANGE, DM_FALSE);
  af__arr_release_widgets();
  g_free(g_pcArrLastJson);
  g_pcArrLastJson = NULL;
  if (bWasVis)
  {
    af__arr_post_cmd("{\"cmd\":\"close\"}");
  }
}

void af_shell_arrange_set_html_path(dm_in const char *pcPath)
{
  if (NULL == pcPath)
  {
    g_acArrHtmlOverride[0] = '\0';
    return;
  }
  snprintf(g_acArrHtmlOverride, sizeof(g_acArrHtmlOverride), "%s", pcPath);
}

void af_shell_arrange_show(dm_in bool_t bShow)
{
  if (af_lin_app_is_headless())
  {
    atomic_store(&g_bArrVisible, DM_FALSE);
    return;
  }
  af_plat_run_on_main(af__arr_show_on_main, (void *)(uintptr_t)(bShow ? 1u : 0u));
}

void af_shell_arrange_push_json(dm_in const char *pcJson)
{
  gchar *pcCopy = NULL;

  if (NULL == pcJson)
  {
    return;
  }
  pcCopy = g_strdup(pcJson);
  if (NULL != pcCopy)
  {
    af_plat_run_on_main(af__arr_push_on_main, pcCopy);
  }
}

void af_shell_arrange_push(dm_in const char *pcLayoutJson)
{
  af_shell_arrange_push_json(pcLayoutJson);
}

void af_shell_arrange_teardown(void)
{
  af_plat_run_on_main(af__arr_teardown_on_main, NULL);
}

void af_shell_arrange_destroy(void)
{
  af_shell_arrange_teardown();
}

bool_t af_shell_arrange_is_visible(void)
{
  return atomic_load(&g_bArrVisible);
}

void af_shell_arrange_refresh_lang(void)
{
  if (!af_lin_app_is_headless())
  {
    af_plat_run_on_main(af__arr_refresh_lang_on_main, NULL);
  }
}

void af_lin_arrange_on_lang_changed(void)
{
  af_shell_arrange_refresh_lang();
}
