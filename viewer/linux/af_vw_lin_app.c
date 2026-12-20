/**
 * @file    af_vw_lin_app.c
 * @brief   Linux 桌面控端应用壳：GtkApplication、afar://ui/ 协议、WebKitGTK 6.0 桥接与窗口退进程闭环。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "vw_lin_app"

#include "af_vw_lin_internal.h"

#include <limits.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef struct af__lin_req_route { uint64 u64NativeId, u64JsId; bool_t bFromHud, bUsed; } af__lin_req_route_st;
typedef struct af__lin_reply_task { uint64 u64JsId; bool_t bFromHud; char *pcJson; } af__lin_reply_task_st;
typedef struct af__lin_eval_task { char acTarget[16]; char *pcJs; } af__lin_eval_task_st;

static af_vw_lin_ctx_st g_stVwCtx;
static af__lin_req_route_st g_astReqRoutes[AF_VW_LIN_REQ_MAP_MAX];
static uint32 g_u32ReqRouteHead;
static _Atomic uint64 g_a64NextReqId;
static _Atomic uint64 g_a64LinWakeTickMs;
static bool_t g_bLinUiReady, g_bLinColdShowPending;
static guint g_uLinColdShowTimer;
static uint64 g_u64LinOpenStartMs, g_u64LinWvReadyMs;

static void af__reveal_console_on_ui(dm_in bool_t bWarm);

static uint64 af__lin_mono_ms(void) {
  struct timespec stTs;
  return (0 == clock_gettime(CLOCK_MONOTONIC, &stTs))
             ? (((uint64)stTs.tv_sec * 1000ULL) + ((uint64)stTs.tv_nsec / 1000000ULL))
             : 0ULL;
}

af_vw_lin_ctx_st *af_vw_lin_ctx(void) { return &g_stVwCtx; }

static void af__cp(dm_out char *pcDst, dm_in size_t uCap, dm_in const char *pcSrc) {
  if ((NULL != pcDst) && (uCap > 0u)) { (void)snprintf(pcDst, uCap, "%s", (NULL != pcSrc) ? pcSrc : ""); }
}

static bool_t af__has_display_env(void) {
  const char *pcWl = getenv("WAYLAND_DISPLAY");
  const char *pcX = getenv("DISPLAY");
  return (((NULL != pcWl) && ('\0' != pcWl[0])) || ((NULL != pcX) && ('\0' != pcX[0]))) ? DM_TRUE : DM_FALSE;
}

/* ---- HUD 待冲刷保序 FIFO 队列（8 槽环形缓冲，避免单槽覆盖丢失） ---- */

void af_vw_lin_hud_q_push(dm_io af_vw_lin_hud_q_st *pstQ, dm_io char *pcJsOwned) {
  uint32 u32Tail = 0u;
  if ((NULL == pstQ) || (NULL == pcJsOwned)) { return; }
  if (pstQ->u32Cnt >= AF_VW_LIN_HUD_Q_MAX) {
    char *pcOld = pstQ->apcItems[pstQ->u32Head];
    pstQ->apcItems[pstQ->u32Head] = NULL;
    pstQ->u32Head = (pstQ->u32Head + 1u) % AF_VW_LIN_HUD_Q_MAX;
    pstQ->u32Cnt--;
    if (NULL != pcOld) { dm_free_tag(pcOld); }
  }
  u32Tail = (pstQ->u32Head + pstQ->u32Cnt) % AF_VW_LIN_HUD_Q_MAX;
  pstQ->apcItems[u32Tail] = pcJsOwned;
  pstQ->u32Cnt++;
}

char *af_vw_lin_hud_q_pop(dm_io af_vw_lin_hud_q_st *pstQ) {
  char *pcItem = NULL;
  if ((NULL == pstQ) || (0u == pstQ->u32Cnt)) { return NULL; }
  pcItem = pstQ->apcItems[pstQ->u32Head];
  pstQ->apcItems[pstQ->u32Head] = NULL;
  pstQ->u32Head = (pstQ->u32Head + 1u) % AF_VW_LIN_HUD_Q_MAX;
  pstQ->u32Cnt--;
  return pcItem;
}

void af_vw_lin_hud_q_clear(dm_io af_vw_lin_hud_q_st *pstQ) {
  char *pcItem = NULL;
  if (NULL == pstQ) { return; }
  while (NULL != (pcItem = af_vw_lin_hud_q_pop(pstQ))) { dm_free_tag(pcItem); }
  pstQ->u32Head = 0u;
}

static uint64 af__req_map_alloc(dm_in uint64 u64JsId, dm_in bool_t bFromHud) {
  uint64 u64NativeId = atomic_fetch_add(&g_a64NextReqId, 1ULL) + 1ULL;
  uint32 i = 0u, u32Slot = 0u;
  if (!g_stVwCtx.bLockInit) { return u64NativeId; }
  (void)pthread_mutex_lock(&g_stVwCtx.stLock);
  u32Slot = g_u32ReqRouteHead;
  for (i = 0u; i < AF_VW_LIN_REQ_MAP_MAX; i++) {
    uint32 u32Idx = (u32Slot + i) % AF_VW_LIN_REQ_MAP_MAX;
    if (!g_astReqRoutes[u32Idx].bUsed) { u32Slot = u32Idx; break; }
  }
  g_astReqRoutes[u32Slot].u64NativeId = u64NativeId;
  g_astReqRoutes[u32Slot].u64JsId = u64JsId;
  g_astReqRoutes[u32Slot].bFromHud = bFromHud;
  g_astReqRoutes[u32Slot].bUsed = DM_TRUE;
  g_u32ReqRouteHead = (u32Slot + 1u) % AF_VW_LIN_REQ_MAP_MAX;
  (void)pthread_mutex_unlock(&g_stVwCtx.stLock);
  return u64NativeId;
}

static bool_t af__req_map_take(dm_in uint64 u64NativeId, dm_out uint64 *pu64JsId, dm_out bool_t *pbFromHud) {
  uint32 i = 0u;
  bool_t bFound = DM_FALSE;
  if ((NULL == pu64JsId) || (NULL == pbFromHud) || (!g_stVwCtx.bLockInit)) { return DM_FALSE; }
  *pu64JsId = 0u; *pbFromHud = DM_FALSE;
  (void)pthread_mutex_lock(&g_stVwCtx.stLock);
  for (i = 0u; i < AF_VW_LIN_REQ_MAP_MAX; i++) {
    if (g_astReqRoutes[i].bUsed && (g_astReqRoutes[i].u64NativeId == u64NativeId)) {
      *pu64JsId = g_astReqRoutes[i].u64JsId;
      *pbFromHud = g_astReqRoutes[i].bFromHud;
      g_astReqRoutes[i].bUsed = DM_FALSE;
      g_astReqRoutes[i].u64NativeId = 0u;
      g_astReqRoutes[i].u64JsId = 0u;
      bFound = DM_TRUE;
      break;
    }
  }
  (void)pthread_mutex_unlock(&g_stVwCtx.stLock);
  return bFound;
}

/* ---- afar://ui/ URI Scheme ---- */

static const char *af__mime_for_path(dm_in const char *pcPath) {
  const char *pcDot = (NULL != pcPath) ? strrchr(pcPath, '.') : NULL;
  if (NULL == pcDot) { return "application/octet-stream"; }
  if (0 == strcmp(pcDot, ".html")) { return "text/html; charset=utf-8"; }
  if (0 == strcmp(pcDot, ".js")) { return "application/javascript; charset=utf-8"; }
  if (0 == strcmp(pcDot, ".css")) { return "text/css; charset=utf-8"; }
  if (0 == strcmp(pcDot, ".svg")) { return "image/svg+xml"; }
  if (0 == strcmp(pcDot, ".png")) { return "image/png"; }
  if (0 == strcmp(pcDot, ".json")) { return "application/json; charset=utf-8"; }
  return "application/octet-stream";
}

static bool_t af__uri_extract_rel(dm_in const char *pcUri, dm_out char *pcRel, dm_in size_t uCap) {
  const char *pcP = NULL;
  size_t i = 0u;
  if ((NULL == pcUri) || (NULL == pcRel) || (uCap < 2u) || (0 != strncmp(pcUri, "afar://ui/", 10u))) {
    return DM_FALSE;
  }
  pcP = ('\0' != pcUri[10]) ? (pcUri + 10u) : "index.html";
  while (('\0' != pcP[i]) && ('?' != pcP[i]) && ('#' != pcP[i]) && ((i + 1u) < uCap)) {
    if ('\\' == pcP[i]) { return DM_FALSE; }
    pcRel[i] = pcP[i];
    i++;
  }
  pcRel[i] = '\0';
  return (('\0' != pcRel[0]) && ('/' != pcRel[0]) && (NULL == strstr(pcRel, ".."))) ? DM_TRUE : DM_FALSE;
}

static void af__uri_fail(dm_io WebKitURISchemeRequest *pReq, dm_in gint iCode, dm_in const char *pcMsg) {
  GError *pErr = g_error_new(G_IO_ERROR, iCode, "%s", pcMsg);
  webkit_uri_scheme_request_finish_error(pReq, pErr);
  g_error_free(pErr);
}

static void af__on_afar_uri(WebKitURISchemeRequest *pReq, gpointer pvUser) {
  const gchar *pcUri = webkit_uri_scheme_request_get_uri(pReq);
  char acRel[256], acJoin[AF_VW_LIN_PATH_MAX + 260u], acRealBase[PATH_MAX], acRealFile[PATH_MAX];
  gchar *pcData = NULL;
  gsize uLen = 0u;
  GInputStream *pStream = NULL;
  GError *pErr = NULL;
  size_t uBaseLen = 0u;
  (void)pvUser;
  if (!af__uri_extract_rel(pcUri, acRel, sizeof(acRel))) {
    af__uri_fail(pReq, G_IO_ERROR_INVALID_ARGUMENT, "invalid afar uri");
    return;
  }
  (void)snprintf(acJoin, sizeof(acJoin), "%s/%s", g_stVwCtx.acUiDir, acRel);
  if ((NULL == realpath(g_stVwCtx.acUiDir, acRealBase)) || (NULL == realpath(acJoin, acRealFile))) {
    af__uri_fail(pReq, G_IO_ERROR_NOT_FOUND, "ui asset not found");
    return;
  }
  uBaseLen = strlen(acRealBase);
  if ((0 != strncmp(acRealFile, acRealBase, uBaseLen)) ||
      (('\0' != acRealFile[uBaseLen]) && ('/' != acRealFile[uBaseLen]))) {
    af__uri_fail(pReq, G_IO_ERROR_PERMISSION_DENIED, "ui path escape denied");
    return;
  }
  if (!g_file_get_contents(acRealFile, &pcData, &uLen, &pErr)) {
    webkit_uri_scheme_request_finish_error(pReq, pErr);
    g_error_free(pErr);
    return;
  }
  pStream = g_memory_input_stream_new_from_data(pcData, (gssize)uLen, g_free);
  webkit_uri_scheme_request_finish(pReq, pStream, (gint64)uLen, af__mime_for_path(acRealFile));
  g_object_unref(pStream);
}

static void af__ensure_uri_scheme(void) {
  WebKitWebContext *pWebCtx = NULL;
  if (g_stVwCtx.bSchemeRegistered) { return; }
  pWebCtx = webkit_web_context_get_default();
  if (NULL != pWebCtx) {
    webkit_web_context_register_uri_scheme(pWebCtx, "afar", af__on_afar_uri, NULL, NULL);
    g_stVwCtx.bSchemeRegistered = DM_TRUE;
  }
}

/* ---- afarBridge JS 桥接与反向推送 ---- */

static gboolean af__close_console_idle(gpointer pvData) {
  (void)pvData;
  if (NULL != g_stVwCtx.pConsoleWin) { gtk_window_close(g_stVwCtx.pConsoleWin); }
  return G_SOURCE_REMOVE;
}

static void af__handle_win_chrome(dm_in const char *pcAction) {
  if ((NULL == pcAction) || (NULL == g_stVwCtx.pConsoleWin)) { return; }
  if (0 == strcmp(pcAction, "minimize")) {
    gtk_window_minimize(g_stVwCtx.pConsoleWin);
  } else if ((0 == strcmp(pcAction, "toggle_maximize")) || (0 == strcmp(pcAction, "maximize"))) {
    if (gtk_window_is_maximized(g_stVwCtx.pConsoleWin)) {
      gtk_window_unmaximize(g_stVwCtx.pConsoleWin);
    } else {
      gtk_window_maximize(g_stVwCtx.pConsoleWin);
    }
  } else if (0 == strcmp(pcAction, "close")) {
    (void)g_idle_add(af__close_console_idle, NULL);
  } else if (0 == strcmp(pcAction, "ui_ready")) {
    if (g_bLinColdShowPending) { af__reveal_console_on_ui(DM_FALSE); }
  }
}

static void af__on_bridge_msg(WebKitUserContentManager *pUcm, JSCValue *pVal, gpointer pvUser) {
  bool_t bFromHud = (0u != (uintptr_t)pvUser) ? DM_TRUE : DM_FALSE;
  gchar *pcRaw = NULL;
  yyjson_doc *pstDoc = NULL;
  yyjson_val *pstRoot = NULL, *pstId = NULL, *pstArgs = NULL;
  uint64 u64JsId = 0u, u64NativeId = 0u;
  const char *pcCmd = NULL;
  char *pcArgsStr = NULL;
  (void)pUcm;
  if (NULL == pVal) { return; }
  pcRaw = jsc_value_is_string(pVal) ? jsc_value_to_string(pVal) : jsc_value_to_json(pVal, 0u);
  if ((NULL == pcRaw) || ('\0' == pcRaw[0])) { g_free(pcRaw); return; }
  pstDoc = af_json_read_sensitive(pcRaw, strlen(pcRaw), 131072u, NULL);
  dm_mem_zeroize(pcRaw, strlen(pcRaw));
  g_free(pcRaw);
  pstRoot = (NULL != pstDoc) ? yyjson_doc_get_root(pstDoc) : NULL;
  if (!yyjson_is_obj(pstRoot)) {
    if (NULL != pstDoc) { yyjson_doc_free(pstDoc); }
    return;
  }
  pstId = yyjson_obj_get(pstRoot, "id");
  u64JsId = yyjson_is_uint(pstId) ? yyjson_get_uint(pstId) : (uint64)yyjson_get_sint(pstId);
  pcCmd = yyjson_get_str(yyjson_obj_get(pstRoot, "cmd"));
  pstArgs = yyjson_obj_get(pstRoot, "args");
  if ((NULL != pcCmd) && ('\0' != pcCmd[0])) {
    if (0 == strcmp(pcCmd, "win_chrome")) {
      const char *pcAction = NULL;
      if (yyjson_is_obj(pstArgs)) {
        pcAction = yyjson_get_str(yyjson_obj_get(pstArgs, "action"));
        if (NULL == pcAction) { pcAction = yyjson_get_str(yyjson_obj_get(pstArgs, "op")); }
      }
      u64NativeId = af__req_map_alloc(u64JsId, bFromHud);
      if ((NULL != pcAction) && (0 == strcmp(pcAction, "fullscreen_state"))) {
        bool_t bFs = af_vw_lin_gfx_is_fullscreen();
        af_vw_lin_cmd_reply(u64NativeId, bFs ? "{\"ok\":true,\"data\":{\"fullscreen\":true}}"
                                             : "{\"ok\":true,\"data\":{\"fullscreen\":false}}");
        yyjson_doc_free(pstDoc);
        return;
      }
      if ((NULL != pcAction) && (0 == strcmp(pcAction, "toggle_fullscreen"))) {
        bool_t bNext = (NULL != g_stVwCtx.pStreamWin)
                           ? (af_vw_lin_gfx_is_fullscreen() ? DM_FALSE : DM_TRUE)
                           : DM_FALSE;
        af_vw_lin_gfx_toggle_fullscreen();
        af_vw_lin_cmd_reply(u64NativeId, bNext ? "{\"ok\":true,\"data\":{\"fullscreen\":true}}"
                                               : "{\"ok\":true,\"data\":{\"fullscreen\":false}}");
        yyjson_doc_free(pstDoc);
        return;
      }
      af_vw_lin_cmd_reply(u64NativeId, "{\"ok\":true,\"data\":{}}");
      af__handle_win_chrome(pcAction);
      yyjson_doc_free(pstDoc);
      return;
    }
    if (NULL != pstArgs) {
      yyjson_mut_doc *pstMD = yyjson_mut_doc_new(af_json_alc_sensitive());
      if (NULL != pstMD) {
        yyjson_mut_doc_set_root(pstMD, yyjson_val_mut_copy(pstMD, pstArgs));
        pcArgsStr = af_json_write_mut_sensitive(pstMD, NULL);
        yyjson_mut_doc_free(pstMD);
      }
    }
    u64NativeId = af__req_map_alloc(u64JsId, bFromHud);
    if (DM_SUCCESS != af_client_invoke_async(u64NativeId, pcCmd, (NULL != pcArgsStr) ? pcArgsStr : "{}")) {
      af_vw_lin_cmd_reply(u64NativeId, "{\"ok\":false,\"err\":{\"code\":\"internal\",\"message\":\"invoke failed\"}}");
    }
    if (NULL != pcArgsStr) { af_json_free_str_sensitive(pcArgsStr); }
  }
  yyjson_doc_free(pstDoc);
}

static void af__flush_hud_queue(dm_io WebKitWebView *pView) {
  char *apcDrain[AF_VW_LIN_HUD_Q_MAX];
  uint32 u32Cnt = 0u, i = 0u;
  if ((NULL == pView) || (!g_stVwCtx.bLockInit)) { return; }
  (void)pthread_mutex_lock(&g_stVwCtx.stLock);
  while (u32Cnt < AF_VW_LIN_HUD_Q_MAX) {
    char *pcJs = af_vw_lin_hud_q_pop(&g_stVwCtx.stHudQueue);
    if (NULL == pcJs) { break; }
    apcDrain[u32Cnt++] = pcJs;
  }
  (void)pthread_mutex_unlock(&g_stVwCtx.stLock);
  for (i = 0u; i < u32Cnt; i++) {
    webkit_web_view_evaluate_javascript(pView, apcDrain[i], -1, NULL, NULL, NULL, NULL, NULL);
    dm_free_tag(apcDrain[i]);
  }
}

static void af__on_webview_load(WebKitWebView *pView, WebKitLoadEvent eEv, gpointer pvUser) {
  bool_t bIsHud = (0u != (uintptr_t)pvUser) ? DM_TRUE : DM_FALSE;
  if (WEBKIT_LOAD_FINISHED != eEv) { return; }
  if (bIsHud) {
    g_stVwCtx.bHudLoaded = DM_TRUE;
    af__flush_hud_queue(pView);
    return;
  }
  g_stVwCtx.bConsoleLoaded = DM_TRUE;
  g_u64LinWvReadyMs = af__lin_mono_ms();
}

static void af__inject_shim_script(dm_io WebKitUserContentManager *pUcm) {
  char acPath[AF_VW_LIN_PATH_MAX + 32u];
  gchar *pcShim = NULL;
  gsize uLen = 0u;
  WebKitUserScript *pScript = NULL;
  (void)snprintf(acPath, sizeof(acPath), "%s/shim_desktop.js", g_stVwCtx.acUiDir);
  if (!g_file_get_contents(acPath, &pcShim, &uLen, NULL)) { return; }
  pScript = webkit_user_script_new(pcShim, WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES,
                                   WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START, NULL, NULL);
  g_free(pcShim);
  if (NULL != pScript) {
    webkit_user_content_manager_add_script(pUcm, pScript);
    webkit_user_script_unref(pScript);
  }
}

WebKitWebView *af_vw_lin_create_webview(dm_in const char *pcUri, dm_in bool_t bTransparent, dm_in bool_t bIsHud) {
  WebKitWebView *pView = NULL;
  WebKitUserContentManager *pUcm = NULL;
  af__ensure_uri_scheme();
  pView = WEBKIT_WEB_VIEW(webkit_web_view_new());
  if (NULL == pView) { return NULL; }
  pUcm = webkit_web_view_get_user_content_manager(pView);
  if (NULL != pUcm) {
    af__inject_shim_script(pUcm);
    (void)g_signal_connect(pUcm, "script-message-received::afarBridge",
                           G_CALLBACK(af__on_bridge_msg), (gpointer)(uintptr_t)(bIsHud ? 1u : 0u));
    (void)webkit_user_content_manager_register_script_message_handler(pUcm, "afarBridge", NULL);
  }
  if (bTransparent) {
    GdkRGBA stClear = {0.0f, 0.0f, 0.0f, 0.0f};
    webkit_web_view_set_background_color(pView, &stClear);
  } else {
    GdkRGBA stWhite = {1.0f, 1.0f, 1.0f, 1.0f};
    webkit_web_view_set_background_color(pView, &stWhite);
  }
  if (bIsHud && (NULL != g_stVwCtx.pStreamWin)) {
    gtk_window_set_icon_name(g_stVwCtx.pStreamWin, "afar");
  }
  (void)g_signal_connect(pView, "load-changed", G_CALLBACK(af__on_webview_load),
                         (gpointer)(uintptr_t)(bIsHud ? 1u : 0u));
  if ((NULL != pcUri) && ('\0' != pcUri[0])) { webkit_web_view_load_uri(pView, pcUri); }
  return pView;
}

static gboolean af__eval_js_idle(gpointer pvData) {
  af__lin_eval_task_st *pstT = (af__lin_eval_task_st *)pvData;
  WebKitWebView *pView = NULL;
  bool_t bLoaded = DM_FALSE;
  if (NULL == pstT) { return G_SOURCE_REMOVE; }
  if (0 == strcmp(pstT->acTarget, "hud")) {
    pView = g_stVwCtx.pHudView; bLoaded = g_stVwCtx.bHudLoaded;
    if ((NULL != pView) && (!bLoaded) && (NULL != pstT->pcJs) && g_stVwCtx.bLockInit) {
      (void)pthread_mutex_lock(&g_stVwCtx.stLock);
      af_vw_lin_hud_q_push(&g_stVwCtx.stHudQueue, pstT->pcJs);
      pstT->pcJs = NULL;
      (void)pthread_mutex_unlock(&g_stVwCtx.stLock);
    }
  } else {
    pView = g_stVwCtx.pConsoleView; bLoaded = g_stVwCtx.bConsoleLoaded;
  }
  if ((NULL != pView) && bLoaded && (NULL != pstT->pcJs)) {
    webkit_web_view_evaluate_javascript(pView, pstT->pcJs, -1, NULL, NULL, NULL, NULL, NULL);
  }
  if (NULL != pstT->pcJs) { dm_free_tag(pstT->pcJs); }
  dm_free_tag(pstT);
  return G_SOURCE_REMOVE;
}

void af_vw_lin_eval_js(dm_in const char *pcTarget, dm_in const char *pcJs) {
  af__lin_eval_task_st *pstT = NULL;
  size_t uLen = 0u;
  if ((NULL == pcJs) || ('\0' == pcJs[0]) || (!g_stVwCtx.bGtkReady)) { return; }
  pstT = (af__lin_eval_task_st *)dm_calloc_tag(1u, sizeof(*pstT), AF_TAG_VIEWER_UI);
  if (NULL == pstT) { return; }
  uLen = strlen(pcJs);
  pstT->pcJs = (char *)dm_malloc_tag(uLen + 1u, AF_TAG_VIEWER_UI);
  if (NULL == pstT->pcJs) { dm_free_tag(pstT); return; }
  memcpy(pstT->pcJs, pcJs, uLen + 1u);
  af__cp(pstT->acTarget, sizeof(pstT->acTarget), (NULL != pcTarget) ? pcTarget : "console");
  (void)g_idle_add(af__eval_js_idle, pstT);
}

static gboolean af__cmd_reply_idle(gpointer pvData) {
  af__lin_reply_task_st *pstT = (af__lin_reply_task_st *)pvData;
  WebKitWebView *pView = NULL;
  gchar *pcJs = NULL;
  if (NULL == pstT) { return G_SOURCE_REMOVE; }
  pView = pstT->bFromHud ? g_stVwCtx.pHudView : g_stVwCtx.pConsoleView;
  if ((NULL != pView) && (NULL != pstT->pcJson)) {
    pcJs = g_strdup_printf("window.__afarNativeReply && window.__afarNativeReply(%llu, %s);",
                           (unsigned long long)pstT->u64JsId, pstT->pcJson);
    if (NULL != pcJs) {
      webkit_web_view_evaluate_javascript(pView, pcJs, -1, NULL, NULL, NULL, NULL, NULL);
      dm_mem_zeroize(pcJs, strlen(pcJs));
      g_free(pcJs);
    }
  }
  if (NULL != pstT->pcJson) { dm_mem_zeroize(pstT->pcJson, strlen(pstT->pcJson)); dm_free_tag(pstT->pcJson); }
  dm_free_tag(pstT);
  return G_SOURCE_REMOVE;
}

void af_vw_lin_cmd_reply(dm_in uint64 u64ReqId, dm_in const char *pcJson) {
  af__lin_reply_task_st *pstT = NULL;
  size_t uLen = 0u;
  uint64 u64JsId = 0u;
  bool_t bFromHud = DM_FALSE;
  if (!af__req_map_take(u64ReqId, &u64JsId, &bFromHud)) { return; }
  if ((NULL == pcJson) || (!g_stVwCtx.bGtkReady)) { return; }
  pstT = (af__lin_reply_task_st *)dm_calloc_tag(1u, sizeof(*pstT), AF_TAG_VIEWER_UI);
  if (NULL == pstT) { return; }
  uLen = strlen(pcJson);
  pstT->u64JsId = u64JsId;
  pstT->bFromHud = bFromHud;
  pstT->pcJson = (char *)dm_malloc_tag(uLen + 1u, AF_TAG_VIEWER_UI);
  if (NULL == pstT->pcJson) { dm_free_tag(pstT); return; }
  memcpy(pstT->pcJson, pcJson, uLen + 1u);
  (void)g_idle_add(af__cmd_reply_idle, pstT);
}

void af_vw_lin_push_hud_banner(dm_in const char *pcText, dm_in uint32 u32DurationMs) {
  yyjson_mut_doc *pstD = yyjson_mut_doc_new(af_json_alc());
  char *pcQuoted = NULL, *pcJs = NULL;
  if ((NULL == pstD) || (NULL == pcText)) {
    if (NULL != pstD) { yyjson_mut_doc_free(pstD); }
    return;
  }
  yyjson_mut_doc_set_root(pstD, yyjson_mut_str(pstD, pcText));
  pcQuoted = af_json_write_mut(pstD, NULL);
  yyjson_mut_doc_free(pstD);
  if (NULL == pcQuoted) { return; }
  pcJs = (char *)dm_malloc_tag(strlen(pcQuoted) + 96u, AF_TAG_VIEWER_UI);
  if (NULL != pcJs) {
    (void)snprintf(pcJs, strlen(pcQuoted) + 96u,
                   "window.__afarHudBanner&&window.__afarHudBanner(%s,%u);",
                   pcQuoted, (unsigned)u32DurationMs);
    af_vw_lin_eval_js("hud", pcJs);
    dm_free_tag(pcJs);
  }
  af_json_free_str(pcQuoted);
}

/* ---- 主控台窗口与退进程闭环 ---- */

void af_vw_lin_on_win_closed(dm_in bool_t bIsStream) {
  if (bIsStream) {
    atomic_store(&g_stVwCtx.bStreamOpen, DM_FALSE);
    if (g_stVwCtx.bLockInit) {
      (void)pthread_mutex_lock(&g_stVwCtx.stLock);
      af_vw_lin_hud_q_clear(&g_stVwCtx.stHudQueue);
      (void)pthread_mutex_unlock(&g_stVwCtx.stLock);
    }
  } else { atomic_store(&g_stVwCtx.bConsoleOpen, DM_FALSE); }
  if ((!atomic_load(&g_stVwCtx.bConsoleOpen)) && (!atomic_load(&g_stVwCtx.bStreamOpen))) {
    if ((!atomic_exchange(&g_stVwCtx.bQuitNotified, DM_TRUE)) &&
        (NULL != g_stVwCtx.stCfg.pfOnAllWindowsClosed)) {
      g_stVwCtx.stCfg.pfOnAllWindowsClosed();
    }
  }
}

static void af__lin_cancel_cold_timer(void) {
  if (0u != g_uLinColdShowTimer) { (void)g_source_remove(g_uLinColdShowTimer); g_uLinColdShowTimer = 0u; }
  g_bLinColdShowPending = DM_FALSE;
}

static void af__reveal_console_on_ui(dm_in bool_t bWarm) {
  uint64 u64Wake = atomic_exchange_explicit(&g_a64LinWakeTickMs, 0ULL, memory_order_acq_rel);
  uint64 u64Now = af__lin_mono_ms();
  uint64 u64Ipc = ((0ULL != u64Wake) && (u64Now >= u64Wake)) ? (u64Now - u64Wake) : 0ULL;
  uint64 u64Wv = ((!bWarm) && (g_u64LinWvReadyMs > g_u64LinOpenStartMs)) ? (g_u64LinWvReadyMs - g_u64LinOpenStartMs) : 0ULL;
  if (NULL == g_stVwCtx.pConsoleWin) { return; }
  af__lin_cancel_cold_timer(); g_bLinUiReady = DM_TRUE;
  gtk_widget_set_visible(GTK_WIDGET(g_stVwCtx.pConsoleWin), TRUE);
  gtk_window_present(g_stVwCtx.pConsoleWin);
  if (bWarm && (NULL != g_stVwCtx.pConsoleView) && g_stVwCtx.bConsoleLoaded) {
    webkit_web_view_evaluate_javascript(g_stVwCtx.pConsoleView, "window.__afarConsoleVis&&window.__afarConsoleVis(true);", -1, NULL, NULL, NULL, NULL, NULL);
  }
  u64Now = af__lin_mono_ms();
  DM_LOG_INFO("[vw_lin_app] console_open %s ipc_ms=%llu wv2_ms=%llu show_ms=%llu",
              bWarm ? "warm" : "cold", (unsigned long long)u64Ipc, (unsigned long long)u64Wv,
              (unsigned long long)((u64Now > g_u64LinOpenStartMs) ? (u64Now - g_u64LinOpenStartMs) : 0ULL));
}

static gboolean af__cold_show_timeout(gpointer pvData) {
  (void)pvData; g_uLinColdShowTimer = 0u;
  if (g_bLinColdShowPending && (!atomic_load(&g_stVwCtx.bQuitRequested))) { af__reveal_console_on_ui(DM_FALSE); }
  return G_SOURCE_REMOVE;
}

static gboolean af__on_console_close_req(GtkWindow *pWin, gpointer pvUser) {
  (void)pvUser;
  af__lin_cancel_cold_timer();
  if (!atomic_load(&g_stVwCtx.bQuitRequested)) {
    gtk_widget_set_visible(GTK_WIDGET(pWin), FALSE);
    if ((NULL != g_stVwCtx.pConsoleView) && g_stVwCtx.bConsoleLoaded) {
      webkit_web_view_evaluate_javascript(g_stVwCtx.pConsoleView, "window.__afarConsoleVis&&window.__afarConsoleVis(false);", -1, NULL, NULL, NULL, NULL, NULL);
    }
    return TRUE;
  }
  g_bLinUiReady = DM_FALSE; g_stVwCtx.bConsoleLoaded = DM_FALSE;
  if (NULL != g_stVwCtx.pConsoleView) {
    WebKitUserContentManager *pUcm = webkit_web_view_get_user_content_manager(g_stVwCtx.pConsoleView);
    if (NULL != pUcm) { webkit_user_content_manager_unregister_script_message_handler(pUcm, "afarBridge", NULL); }
    webkit_web_view_terminate_web_process(g_stVwCtx.pConsoleView); g_stVwCtx.pConsoleView = NULL;
  }
  g_stVwCtx.pConsoleWin = NULL; af_vw_lin_on_win_closed(DM_FALSE);
  return FALSE;
}

static void af__ensure_console_css(void) {
  static bool_t s_bCssLoaded = DM_FALSE;
  static const char k_acCss[] =
      "window.afar-console-win { background-color: #ffffff; background-image: none; }\n"
      "headerbar.afar-flat-header { background-color: #ffffff; background-image: none;"
      " color: #111111; border: none; border-bottom: none; box-shadow: none;"
      " min-height: 36px; padding: 0 6px; }\n"
      "headerbar.afar-flat-header:backdrop { background-color: #ffffff; background-image: none;"
      " color: #6b6b6b; border: none; box-shadow: none; }\n"
      "headerbar.afar-flat-header windowcontrols button { color: #111111;"
      " background: transparent; background-image: none; border: none; box-shadow: none;"
      " min-width: 28px; min-height: 28px; padding: 0; border-radius: 6px; }\n"
      "headerbar.afar-flat-header windowcontrols button:hover { background-color: rgba(17, 17, 17, 0.08); }\n"
      "headerbar.afar-flat-header windowcontrols button:active { background-color: rgba(17, 17, 17, 0.14); }\n"
      "headerbar.afar-flat-header windowcontrols button.close:hover { background-color: #d6331c; color: #ffffff; }\n"
      "headerbar.afar-flat-header windowcontrols button image { color: inherit; }\n";
  GdkDisplay *pDpy = NULL;
  GtkCssProvider *pCss = NULL;
  if (s_bCssLoaded) { return; }
  pDpy = gdk_display_get_default();
  if (NULL == pDpy) { return; }
  pCss = gtk_css_provider_new();
  if (NULL == pCss) { return; }
#if GTK_CHECK_VERSION(4, 12, 0)
  gtk_css_provider_load_from_string(pCss, k_acCss);
#else
  gtk_css_provider_load_from_data(pCss, k_acCss, -1);
#endif
  gtk_style_context_add_provider_for_display(pDpy, GTK_STYLE_PROVIDER(pCss),
                                             GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  g_object_unref(pCss);
  s_bCssLoaded = DM_TRUE;
}

static gboolean af__show_console_idle(gpointer pvData) {
  (void)pvData;
  if (!g_stVwCtx.bGtkReady) { return G_SOURCE_REMOVE; }
  g_u64LinOpenStartMs = af__lin_mono_ms();
  if (NULL == g_stVwCtx.pConsoleWin) {
    GtkWidget *pWin = (NULL != g_stVwCtx.pApp) ? gtk_application_window_new(g_stVwCtx.pApp) : gtk_window_new();
    GtkWidget *pBar = gtk_header_bar_new();
    af__ensure_console_css();
    g_stVwCtx.pConsoleWin = GTK_WINDOW(pWin);
    gtk_window_set_title(g_stVwCtx.pConsoleWin, "Afar"); gtk_window_set_icon_name(g_stVwCtx.pConsoleWin, "afar");
    gtk_window_set_default_size(g_stVwCtx.pConsoleWin, 760, 560); gtk_widget_add_css_class(pWin, "afar-console-win");
    gtk_header_bar_set_title_widget(GTK_HEADER_BAR(pBar), gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0));
    gtk_header_bar_set_show_title_buttons(GTK_HEADER_BAR(pBar), TRUE); gtk_widget_add_css_class(pBar, "afar-flat-header");
    gtk_window_set_titlebar(g_stVwCtx.pConsoleWin, pBar);
    (void)g_signal_connect(g_stVwCtx.pConsoleWin, "close-request", G_CALLBACK(af__on_console_close_req), NULL);
    g_stVwCtx.bConsoleLoaded = DM_FALSE; g_bLinColdShowPending = DM_TRUE; g_bLinUiReady = DM_FALSE; g_u64LinWvReadyMs = 0ULL;
    g_stVwCtx.pConsoleView = af_vw_lin_create_webview("afar://ui/index.html", DM_FALSE, DM_FALSE);
    if (NULL != g_stVwCtx.pConsoleView) { gtk_window_set_child(g_stVwCtx.pConsoleWin, GTK_WIDGET(g_stVwCtx.pConsoleView)); }
    atomic_store(&g_stVwCtx.bConsoleOpen, DM_TRUE); atomic_store(&g_stVwCtx.bQuitNotified, DM_FALSE);
    g_uLinColdShowTimer = g_timeout_add(800u, af__cold_show_timeout, NULL);
    return G_SOURCE_REMOVE;
  }
  if (g_bLinUiReady || (!g_bLinColdShowPending)) { af__reveal_console_on_ui(DM_TRUE); }
  return G_SOURCE_REMOVE;
}

static gboolean af__quit_idle(gpointer pvData) {
  (void)pvData;
  af__lin_cancel_cold_timer(); g_bLinUiReady = DM_FALSE;
  if (NULL != g_stVwCtx.pStreamWin) { af_vw_lin_gfx_close(g_stVwCtx.u64StreamGen); }
  if (NULL != g_stVwCtx.pConsoleWin) {
    GtkWindow *pWin = g_stVwCtx.pConsoleWin;
    g_stVwCtx.pConsoleWin = NULL;
    if (NULL != g_stVwCtx.pConsoleView) {
      webkit_web_view_terminate_web_process(g_stVwCtx.pConsoleView);
      g_stVwCtx.pConsoleView = NULL;
    }
    gtk_window_destroy(pWin);
  }
  if (NULL != g_stVwCtx.pApp) {
    if (g_stVwCtx.bAppHeld) { g_application_release(G_APPLICATION(g_stVwCtx.pApp)); g_stVwCtx.bAppHeld = DM_FALSE; }
    g_application_quit(G_APPLICATION(g_stVwCtx.pApp));
  }
  return G_SOURCE_REMOVE;
}

static void af__on_app_activate(GApplication *pApp, gpointer pvUser) {
  (void)pvUser;
  if (!g_stVwCtx.bAppHeld) { g_application_hold(pApp); g_stVwCtx.bAppHeld = DM_TRUE; }
  if (atomic_load(&g_stVwCtx.bQuitRequested)) { (void)af__quit_idle(NULL); }
}

/* ---- af_viewer_plat.h 公共入口 ---- */

bool_t af_vw_lin_webview_ver(dm_out char *pcOut, dm_in size_t uCap) {
  if ((NULL == pcOut) || (0u == uCap)) { return DM_FALSE; }
  (void)snprintf(pcOut, uCap, "WebKitGTK %u.%u.%u", (unsigned)webkit_get_major_version(),
                 (unsigned)webkit_get_minor_version(), (unsigned)webkit_get_micro_version());
  return DM_TRUE;
}

static uint16 af__probe_monitors_max_fps(void) {
  GdkDisplay *pDpy = gdk_display_get_default();
  GListModel *pMons = (NULL != pDpy) ? gdk_display_get_monitors(pDpy) : NULL;
  int iBestMhz = 0;
  guint i = 0u, uCnt = 0u;
  if (NULL == pMons) { return 60u; }
  uCnt = g_list_model_get_n_items(pMons);
  for (i = 0u; i < uCnt; i++) {
    GdkMonitor *pMon = GDK_MONITOR(g_list_model_get_item(pMons, i));
    if (NULL != pMon) {
      int iMhz = gdk_monitor_get_refresh_rate(pMon);
      if (iMhz > iBestMhz) { iBestMhz = iMhz; }
      g_object_unref(pMon);
    }
  }
  return (iBestMhz >= 110000) ? 120u : 60u;
}

int af_vw_plat_init(dm_in const af_vw_app_cfg_st *pstCfg, dm_out af_cli_plat_ops_st *pstOpsOut) {
  if ((NULL == pstCfg) || (NULL == pstOpsOut)) { return DM_INVALID; }
  memset(&g_stVwCtx, 0, sizeof(g_stVwCtx)); memset(pstOpsOut, 0, sizeof(*pstOpsOut));
  memset(g_astReqRoutes, 0, sizeof(g_astReqRoutes)); g_u32ReqRouteHead = 0u; atomic_init(&g_a64NextReqId, 0ULL);
  atomic_init(&g_a64LinWakeTickMs, 0ULL); g_bLinUiReady = DM_FALSE; g_bLinColdShowPending = DM_FALSE;
  g_uLinColdShowTimer = 0u; g_u64LinOpenStartMs = 0ULL; g_u64LinWvReadyMs = 0ULL;
  atomic_init(&g_stVwCtx.u16MaxFps, 60u);
  g_stVwCtx.stCfg = *pstCfg;
  af__cp(g_stVwCtx.acUiDir, sizeof(g_stVwCtx.acUiDir), pstCfg->pcUiDir);
  af__cp(g_stVwCtx.acDataDir, sizeof(g_stVwCtx.acDataDir), pstCfg->pcDataDir);
  af__cp(g_stVwCtx.acDeviceName, sizeof(g_stVwCtx.acDeviceName), pstCfg->pcDeviceName);
  if (0 == pthread_mutex_init(&g_stVwCtx.stLock, NULL)) { g_stVwCtx.bLockInit = DM_TRUE; }
  if (af__has_display_env() && gtk_init_check()) {
    g_stVwCtx.bGtkReady = DM_TRUE;
    atomic_store(&g_stVwCtx.u16MaxFps, af__probe_monitors_max_fps());
    gtk_window_set_default_icon_name("afar");
    g_stVwCtx.pApp = gtk_application_new("com.afar.viewer", G_APPLICATION_NON_UNIQUE);
    if (NULL != g_stVwCtx.pApp) {
      (void)g_signal_connect(g_stVwCtx.pApp, "activate", G_CALLBACK(af__on_app_activate), NULL);
    }
  }
  (void)af_vw_lin_gfx_init(); (void)af_vw_lin_input_init(); (void)af_vw_lin_media_init();
  pstOpsOut->pfSecretSet = af_vw_lin_secret_set; pstOpsOut->pfSecretGet = af_vw_lin_secret_get;
  pstOpsOut->pfSecretDel = af_vw_lin_secret_del; pstOpsOut->pfMdnsBrowse = af_vw_lin_mdns_browse;
  pstOpsOut->pfProbeCaps = af_vw_lin_probe_caps; pstOpsOut->pfBiometricAuth = af_vw_lin_biometric_auth;
  pstOpsOut->pfStreamOpen = af_vw_lin_gfx_open; pstOpsOut->pfStreamClose = af_vw_lin_gfx_close;
  pstOpsOut->pfVideoSubmit = af_vw_lin_gfx_submit; pstOpsOut->pfAudioPlay = af_vw_lin_audio_play;
  pstOpsOut->pfAudioMicCtrl = af_vw_lin_audio_mic_ctrl; pstOpsOut->pfSetHudHitRects = af_vw_plat_set_hud_hit_rects;
  pstOpsOut->pfSetHotkeyInhibit = af_vw_plat_set_hotkey_inhibit;
  pstOpsOut->pfUiEvalJs = af_vw_lin_eval_js; pstOpsOut->pfCmdReply = af_vw_lin_cmd_reply;
  pstOpsOut->pfRequestPasteLocal = af_vw_lin_input_request_paste_local;
  return DM_SUCCESS;
}

int af_vw_plat_run_loop(void) {
  int iRc = 0;
  if ((!g_stVwCtx.bGtkReady) || (NULL == g_stVwCtx.pApp)) { return 0; }
  atomic_store(&g_stVwCtx.bLoopRunning, DM_TRUE);
  iRc = g_application_run(G_APPLICATION(g_stVwCtx.pApp), 0, NULL);
  atomic_store(&g_stVwCtx.bLoopRunning, DM_FALSE);
  return iRc;
}

void af_vw_plat_quit(void) {
  atomic_store(&g_stVwCtx.bQuitRequested, DM_TRUE);
  if (g_stVwCtx.bGtkReady) { (void)g_idle_add(af__quit_idle, NULL); }
}

void af_vw_plat_note_wake_tick(dm_in uint64 u64TickMs) {
  atomic_store_explicit(&g_a64LinWakeTickMs, u64TickMs, memory_order_release);
}

void af_vw_plat_request_quit(void) { af_vw_plat_quit(); }

void af_vw_plat_fini(void) {
  af_vw_lin_input_fini(); af_vw_lin_gfx_fini(); af_vw_lin_media_fini();
  if (NULL != g_stVwCtx.pApp) { g_object_unref(g_stVwCtx.pApp); g_stVwCtx.pApp = NULL; }
  if (g_stVwCtx.bLockInit) {
    (void)pthread_mutex_lock(&g_stVwCtx.stLock);
    af_vw_lin_hud_q_clear(&g_stVwCtx.stHudQueue);
    (void)pthread_mutex_unlock(&g_stVwCtx.stLock);
    (void)pthread_mutex_destroy(&g_stVwCtx.stLock);
    g_stVwCtx.bLockInit = DM_FALSE;
  }
  g_stVwCtx.bGtkReady = DM_FALSE;
}

void af_vw_plat_show_console(void) {
  if (g_stVwCtx.bGtkReady) { (void)g_idle_add(af__show_console_idle, NULL); }
}

static bool_t af__dir_has_index(dm_in const char *pcDir) {
  char acTest[AF_VW_LIN_PATH_MAX + 32u];
  if ((NULL == pcDir) || ('\0' == pcDir[0])) { return DM_FALSE; }
  (void)snprintf(acTest, sizeof(acTest), "%s/index.html", pcDir);
  return (0 == access(acTest, R_OK)) ? DM_TRUE : DM_FALSE;
}

static void af__resolve_ui_dir(dm_out char *pcUiDir, dm_in size_t uUiCap) {
  const char *pcEnv = getenv("AFAR_UI_DIR");
  char acExe[AF_VW_LIN_PATH_MAX], acCand[AF_VW_LIN_PATH_MAX + 64u];
  ssize_t sLen = 0;
  if ((NULL != pcEnv) && ('\0' != pcEnv[0])) { af__cp(pcUiDir, uUiCap, pcEnv); return; }
  sLen = readlink("/proc/self/exe", acExe, sizeof(acExe) - 1u);
  if (sLen > 0) {
    char *pcSlash = NULL;
    acExe[sLen] = '\0'; pcSlash = strrchr(acExe, '/');
    if (NULL != pcSlash) {
      *pcSlash = '\0';
      (void)snprintf(acCand, sizeof(acCand), "%s/../share/afar/ui", acExe);
      if (af__dir_has_index(acCand)) { af__cp(pcUiDir, uUiCap, acCand); return; }
      (void)snprintf(acCand, sizeof(acCand), "%s/../../ui", acExe);
      if (af__dir_has_index(acCand)) { af__cp(pcUiDir, uUiCap, acCand); return; }
      (void)snprintf(acCand, sizeof(acCand), "%s/../ui", acExe);
      if (af__dir_has_index(acCand)) { af__cp(pcUiDir, uUiCap, acCand); return; }
    }
  }
  if (af__dir_has_index("ui")) { af__cp(pcUiDir, uUiCap, "ui"); return; }
  af__cp(pcUiDir, uUiCap, "/usr/share/afar/ui");
}

int af_vw_plat_default_paths(dm_out char *pcDataDir, dm_in size_t uDataCap,
                             dm_out char *pcUiDir, dm_in size_t uUiCap) {
  const char *pcEnv = NULL;
  struct passwd stPw, *pstRes = NULL;
  char acPwBuf[512];
  if ((NULL != pcDataDir) && (uDataCap > 0u)) {
    pcEnv = getenv("AFAR_DATA_DIR");
    if ((NULL != pcEnv) && ('\0' != pcEnv[0])) { af__cp(pcDataDir, uDataCap, pcEnv); }
    else if ((NULL != (pcEnv = getenv("XDG_DATA_HOME"))) && ('\0' != pcEnv[0])) {
      (void)snprintf(pcDataDir, uDataCap, "%s/Afar", pcEnv);
    } else {
      pcEnv = getenv("HOME");
      if (((NULL == pcEnv) || ('\0' == pcEnv[0])) &&
          (0 == getpwuid_r(getuid(), &stPw, acPwBuf, sizeof(acPwBuf), &pstRes)) && (NULL != pstRes)) {
        pcEnv = pstRes->pw_dir;
      }
      (void)snprintf(pcDataDir, uDataCap, "%s/.local/share/Afar",
                     ((NULL != pcEnv) && ('\0' != pcEnv[0])) ? pcEnv : "/tmp");
    }
  }
  if ((NULL != pcUiDir) && (uUiCap > 0u)) { af__resolve_ui_dir(pcUiDir, uUiCap); }
  return DM_SUCCESS;
}

int af_vw_plat_hostname(dm_out char *pcOut, dm_in size_t uCap) {
  char acHost[256];
  if ((NULL == pcOut) || (0u == uCap)) { return DM_INVALID; }
  memset(acHost, 0, sizeof(acHost));
  if ((0 == gethostname(acHost, sizeof(acHost) - 1u)) && ('\0' != acHost[0])) {
    acHost[sizeof(acHost) - 1u] = '\0';
    af__cp(pcOut, uCap, acHost);
    return DM_SUCCESS;
  }
  af__cp(pcOut, uCap, "linux");
  return DM_SUCCESS;
}
