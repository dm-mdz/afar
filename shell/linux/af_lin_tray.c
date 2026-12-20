/**
 ******************************************************************************
 * @file    af_lin_tray.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Linux 纯 GDBus StatusNotifierItem 托盘、com.canonical.dbusmenu 与桌面通知实现。
 ******************************************************************************
 */

#include "base/af_rt.h"
#include "af_modules.h"
#include "af_ui_ipc.h"
#include "plat/af_plat.h"
#include "af_lin_shell_int.h"

#include <gio/gio.h>

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define AF_SNI_OBJ_PATH  "/StatusNotifierItem"
#define AF_MENU_OBJ_PATH "/MenuBar"

#define AF_MID_ROOT       0
#define AF_MID_STATUS     1
#define AF_MID_SEP1       2
#define AF_MID_CONTROLLER 9
#define AF_MID_SETUP      10
#define AF_MID_PAIR      11
#define AF_MID_ARRANGE   12
#define AF_MID_DISCONN   13
#define AF_MID_SEP2      14
#define AF_MID_AUTOSTART 20
#define AF_MID_LANG      21
#define AF_MID_LANG_SYS  22
#define AF_MID_LANG_ZH   23
#define AF_MID_LANG_EN   24
#define AF_MID_SEP3      30
#define AF_MID_VERSION   31
#define AF_MID_QUIT      32

static const char g_acSniXml[] =
    "<node><interface name='org.kde.StatusNotifierItem'>"
    "<property name='Category' type='s' access='read'/>"
    "<property name='Id' type='s' access='read'/>"
    "<property name='Title' type='s' access='read'/>"
    "<property name='Status' type='s' access='read'/>"
    "<property name='IconName' type='s' access='read'/>"
    "<property name='Menu' type='o' access='read'/>"
    "<property name='ItemIsMenu' type='b' access='read'/>"
    "<property name='ToolTip' type='(sa(iiay)ss)' access='read'/>"
    "<method name='Activate'><arg name='x' type='i' direction='in'/><arg name='y' type='i' direction='in'/></method>"
    "<method name='SecondaryActivate'><arg name='x' type='i' direction='in'/><arg name='y' type='i' direction='in'/></method>"
    "<method name='ContextMenu'><arg name='x' type='i' direction='in'/><arg name='y' type='i' direction='in'/></method>"
    "<method name='Scroll'><arg name='delta' type='i' direction='in'/><arg name='orientation' type='s' direction='in'/></method>"
    "<signal name='NewStatus'><arg name='status' type='s'/></signal>"
    "<signal name='NewIcon'/><signal name='NewToolTip'/>"
    "</interface></node>";

static const char g_acMenuXml[] =
    "<node><interface name='com.canonical.dbusmenu'>"
    "<property name='Version' type='u' access='read'/>"
    "<property name='TextDirection' type='s' access='read'/>"
    "<property name='Status' type='s' access='read'/>"
    "<method name='GetLayout'>"
    "<arg name='parentId' type='i' direction='in'/><arg name='recursionDepth' type='i' direction='in'/>"
    "<arg name='propertyNames' type='as' direction='in'/><arg name='revision' type='u' direction='out'/>"
    "<arg name='layout' type='(ia{sv}av)' direction='out'/></method>"
    "<method name='GetGroupProperties'>"
    "<arg name='ids' type='ai' direction='in'/><arg name='propertyNames' type='as' direction='in'/>"
    "<arg name='properties' type='a(ia{sv})' direction='out'/></method>"
    "<method name='GetProperty'>"
    "<arg name='id' type='i' direction='in'/><arg name='name' type='s' direction='in'/>"
    "<arg name='value' type='v' direction='out'/></method>"
    "<method name='Event'>"
    "<arg name='id' type='i' direction='in'/><arg name='eventId' type='s' direction='in'/>"
    "<arg name='data' type='v' direction='in'/><arg name='timestamp' type='u' direction='in'/></method>"
    "<method name='EventGroup'>"
    "<arg name='events' type='a(isvu)' direction='in'/><arg name='idErrors' type='ai' direction='out'/></method>"
    "<method name='AboutToShow'>"
    "<arg name='id' type='i' direction='in'/><arg name='needUpdate' type='b' direction='out'/></method>"
    "<method name='AboutToShowGroup'>"
    "<arg name='ids' type='ai' direction='in'/><arg name='updatesNeeded' type='ai' direction='out'/>"
    "<arg name='idErrors' type='ai' direction='out'/></method>"
    "<signal name='LayoutUpdated'><arg name='revision' type='u'/><arg name='parent' type='i'/></signal>"
    "</interface></node>";

static pthread_mutex_t g_stTrayMtx = PTHREAD_MUTEX_INITIALIZER;
static af_menu_snap_st g_stTraySnap;
static char g_acLangPref[8] = "";
static bool_t g_bLangLoaded = DM_FALSE;
static bool_t g_bTrayReady = DM_FALSE;
static guint32 g_u32MenuRev = 1u;

static GDBusConnection *g_pBus = NULL;
static GDBusNodeInfo *g_pSniInfo = NULL;
static GDBusNodeInfo *g_pMenuInfo = NULL;
static guint g_uSniRegId = 0u;
static guint g_uMenuRegId = 0u;
static guint g_uWatchId = 0u;

/* ============================ 语言配置与文案翻译 ============================ */

static void af__lang_conf_path(dm_out char *pcOut, dm_in size_t uCap)
{
  const char *pcXdg = getenv("XDG_CONFIG_HOME");
  const char *pcHome = getenv("HOME");

  if ((NULL != pcXdg) && ('\0' != pcXdg[0])) { snprintf(pcOut, uCap, "%s/afar/ui.conf", pcXdg); return; }
  snprintf(pcOut, uCap, "%s/.config/afar/ui.conf",
           ((NULL != pcHome) && ('\0' != pcHome[0])) ? pcHome : "/tmp");
}

static void af__lang_load_once(void)
{
  char acPath[AF_PATH_MAX]; gchar *pcBuf = NULL; gsize uLen = 0u;

  if (g_bLangLoaded) { return; }
  g_bLangLoaded = DM_TRUE; g_acLangPref[0] = '\0';
  af__lang_conf_path(acPath, sizeof(acPath));
  if (g_file_get_contents(acPath, &pcBuf, &uLen, NULL))
  {
    if ((NULL != pcBuf) && (uLen >= 2u))
    {
      if (0 == strncmp(pcBuf, "zh", 2u)) { snprintf(g_acLangPref, sizeof(g_acLangPref), "zh"); }
      else if (0 == strncmp(pcBuf, "en", 2u)) { snprintf(g_acLangPref, sizeof(g_acLangPref), "en"); }
    }
    g_free(pcBuf);
  }
}

static void af__lang_save(dm_in const char *pcVal)
{
  char acPath[AF_PATH_MAX], acDir[AF_PATH_MAX]; char *pcSlash = NULL;

  af__lang_conf_path(acPath, sizeof(acPath));
  snprintf(acDir, sizeof(acDir), "%s", acPath);
  pcSlash = strrchr(acDir, '/');
  if (NULL != pcSlash) { *pcSlash = '\0'; (void)af_plat_mkdir_private(acDir); }
  (void)af_plat_write_atomic(acPath, pcVal, strlen(pcVal));
}

static bool_t af__sys_lang_is_zh(void)
{
  const char *pcLang = getenv("LC_ALL");
  if ((NULL == pcLang) || ('\0' == pcLang[0])) { pcLang = getenv("LC_MESSAGES"); }
  if ((NULL == pcLang) || ('\0' == pcLang[0])) { pcLang = getenv("LANG"); }
  return ((NULL != pcLang) && (0 == strncmp(pcLang, "zh", 2u))) ? DM_TRUE : DM_FALSE;
}

bool_t af_shell_lang_is_zh(void)
{
  bool_t bZh = DM_TRUE;

  (void)pthread_mutex_lock(&g_stTrayMtx);
  af__lang_load_once();
  if (0 == strcmp(g_acLangPref, "zh")) { bZh = DM_TRUE; }
  else if (0 == strcmp(g_acLangPref, "en")) { bZh = DM_FALSE; }
  else { bZh = af__sys_lang_is_zh(); }
  (void)pthread_mutex_unlock(&g_stTrayMtx);
  return bZh;
}

static GDBusConnection *af__tray_get_bus_ref(dm_out bool_t *pbReady)
{
  GDBusConnection *pBus = NULL;

  (void)pthread_mutex_lock(&g_stTrayMtx);
  if (NULL != g_pBus) { pBus = (GDBusConnection *)g_object_ref(g_pBus); }
  if (NULL != pbReady) { *pbReady = g_bTrayReady; }
  (void)pthread_mutex_unlock(&g_stTrayMtx);
  return pBus;
}

static void af__tray_emit_updates(void)
{
  GDBusConnection *pBus = NULL;
  guint32 u32Rev = 0u;

  (void)pthread_mutex_lock(&g_stTrayMtx);
  if ((NULL != g_pBus) && g_bTrayReady)
  {
    pBus = (GDBusConnection *)g_object_ref(g_pBus);
    g_u32MenuRev++;
    u32Rev = g_u32MenuRev;
  }
  (void)pthread_mutex_unlock(&g_stTrayMtx);
  if (NULL == pBus) { return; }
  (void)g_dbus_connection_emit_signal(pBus, NULL, AF_MENU_OBJ_PATH, "com.canonical.dbusmenu",
                                      "LayoutUpdated", g_variant_new("(ui)", u32Rev, 0), NULL);
  (void)g_dbus_connection_emit_signal(pBus, NULL, AF_SNI_OBJ_PATH, "org.kde.StatusNotifierItem",
                                      "NewToolTip", NULL, NULL);
  g_object_unref(pBus);
}

void af_shell_lang_set(dm_in const char *pcLang)
{
  const char *pcStore = "";

  (void)pthread_mutex_lock(&g_stTrayMtx);
  g_bLangLoaded = DM_TRUE;
  if ((NULL != pcLang) && (0 == strncmp(pcLang, "en", 2u)))
  {
    snprintf(g_acLangPref, sizeof(g_acLangPref), "en");
    pcStore = "en";
  }
  else if ((NULL != pcLang) && (0 == strncmp(pcLang, "zh", 2u)))
  {
    snprintf(g_acLangPref, sizeof(g_acLangPref), "zh");
    pcStore = "zh";
  }
  else
  {
    g_acLangPref[0] = '\0';
    pcStore = "";
  }
  (void)pthread_mutex_unlock(&g_stTrayMtx);
  af__lang_save(pcStore);
  af_shell_menu_refresh_lang();
}

static void af__tr_status_line(dm_in const char *pcLine, dm_in bool_t bZh, dm_out char *pcOut,
                               dm_in size_t uCap)
{
  unsigned uCnt = 0u;

  if (bZh)
  {
    snprintf(pcOut, uCap, "%s", ((NULL != pcLine) && ('\0' != pcLine[0])) ? pcLine : "已就绪，未连接");
    return;
  }
  if ((NULL == pcLine) || ('\0' == pcLine[0]) || (0 == strcmp(pcLine, "已就绪，未连接")))
  {
    snprintf(pcOut, uCap, "Ready - Not Connected");
  }
  else if (0 == strncmp(pcLine, "正在直连显示到 ", 22u))
  {
    snprintf(pcOut, uCap, "Streaming to %s", pcLine + 22u);
  }
  else if (0 == strncmp(pcLine, "正在连接", 12u)) { snprintf(pcOut, uCap, "Connecting..."); }
  else if (1 == sscanf(pcLine, "还有 %u 项待配置", &uCnt))
  {
    snprintf(pcOut, uCap, "%u setup item(s) left", uCnt);
  }
  else { snprintf(pcOut, uCap, "%s", pcLine); }
}

static void af__autostart_toggle(void)
{
  char acVerb[16];
  char *apcArgv[1];

  snprintf(acVerb, sizeof(acVerb), "%s",
           af_lin_shell_autostart_enabled() ? "uninstall" : "install");
  apcArgv[0] = acVerb;
  (void)af_plat_service_cmd(1, apcArgv);
  af__tray_emit_updates();
}

/* ============================ dbusmenu 树构造与动作分发 ============================ */

static void af__menu_add_lang_radio(dm_io GVariantBuilder *pstB, dm_in gint32 iId, dm_in bool_t bZh)
{
  const char *pcLbl = (AF_MID_LANG_ZH == iId)
                          ? "中文"
                          : ((AF_MID_LANG_EN == iId) ? "English"
                                                     : (bZh ? "跟随系统" : "Follow System"));
  char acPref[8];
  gint32 iState = 0;

  (void)pthread_mutex_lock(&g_stTrayMtx);
  af__lang_load_once();
  snprintf(acPref, sizeof(acPref), "%s", g_acLangPref);
  (void)pthread_mutex_unlock(&g_stTrayMtx);
  if ((AF_MID_LANG_SYS == iId) && ('\0' == acPref[0])) { iState = 1; }
  if ((AF_MID_LANG_ZH == iId) && (0 == strcmp(acPref, "zh"))) { iState = 1; }
  if ((AF_MID_LANG_EN == iId) && (0 == strcmp(acPref, "en"))) { iState = 1; }
  g_variant_builder_add(pstB, "{sv}", "label", g_variant_new_string(pcLbl));
  g_variant_builder_add(pstB, "{sv}", "toggle-type", g_variant_new_string("radio"));
  g_variant_builder_add(pstB, "{sv}", "toggle-state", g_variant_new_int32(iState));
}

static GVariant *af__menu_item_dict(dm_in gint32 iId, dm_in const af_menu_snap_st *pstSnap,
                                    dm_in bool_t bZh)
{
  GVariantBuilder stB;
  char acBuf[128];

  g_variant_builder_init(&stB, G_VARIANT_TYPE("a{sv}"));
  if ((AF_MID_SEP1 == iId) || (AF_MID_SEP2 == iId) || (AF_MID_SEP3 == iId))
  {
    g_variant_builder_add(&stB, "{sv}", "type", g_variant_new_string("separator"));
    return g_variant_builder_end(&stB);
  }
  if (AF_MID_ROOT == iId)
  {
    g_variant_builder_add(&stB, "{sv}", "children-display", g_variant_new_string("submenu"));
    return g_variant_builder_end(&stB);
  }
  if (AF_MID_STATUS == iId)
  {
    af__tr_status_line(pstSnap->acStatusLine, bZh, acBuf, sizeof(acBuf));
    g_variant_builder_add(&stB, "{sv}", "label", g_variant_new_string(acBuf));
    g_variant_builder_add(&stB, "{sv}", "enabled", g_variant_new_boolean(FALSE));
  }
  else if (AF_MID_CONTROLLER == iId)
  {
    g_variant_builder_add(&stB, "{sv}", "label",
                          g_variant_new_string(bZh ? "打开主控台" : "Open Controller"));
  }
  else if (AF_MID_SETUP == iId)
  {
    g_variant_builder_add(&stB, "{sv}", "label",
                          g_variant_new_string(bZh ? "打开状态与配对窗…" : "Status & Pairing…"));
  }
  else if (AF_MID_PAIR == iId)
  {
    g_variant_builder_add(&stB, "{sv}", "label",
                          g_variant_new_string(bZh ? "配对新 iPad…" : "Pair New iPad…"));
  }
  else if (AF_MID_ARRANGE == iId)
  {
    g_variant_builder_add(&stB, "{sv}", "label",
                          g_variant_new_string(bZh ? "排列显示器…" : "Arrange Displays…"));
  }
  else if (AF_MID_DISCONN == iId)
  {
    g_variant_builder_add(&stB, "{sv}", "label",
                          g_variant_new_string(bZh ? "断开当前 iPad" : "Disconnect iPad"));
  }
  else if (AF_MID_AUTOSTART == iId)
  {
    g_variant_builder_add(&stB, "{sv}", "label",
                          g_variant_new_string(bZh ? "开机自启动" : "Launch at Startup"));
    g_variant_builder_add(&stB, "{sv}", "toggle-type", g_variant_new_string("checkmark"));
    g_variant_builder_add(&stB, "{sv}", "toggle-state",
                          g_variant_new_int32(af_lin_shell_autostart_enabled() ? 1 : 0));
  }
  else if (AF_MID_LANG == iId)
  {
    g_variant_builder_add(&stB, "{sv}", "label",
                          g_variant_new_string(bZh ? "语言 / Language" : "Language / 语言"));
    g_variant_builder_add(&stB, "{sv}", "children-display", g_variant_new_string("submenu"));
  }
  else if ((AF_MID_LANG_SYS == iId) || (AF_MID_LANG_ZH == iId) || (AF_MID_LANG_EN == iId))
  {
    af__menu_add_lang_radio(&stB, iId, bZh);
  }
  else if (AF_MID_VERSION == iId)
  {
    snprintf(acBuf, sizeof(acBuf), "Afar %s",
             ('\0' != pstSnap->acVersion[0]) ? pstSnap->acVersion : AF_VERSION);
    g_variant_builder_add(&stB, "{sv}", "label", g_variant_new_string(acBuf));
    g_variant_builder_add(&stB, "{sv}", "enabled", g_variant_new_boolean(FALSE));
  }
  else if (AF_MID_QUIT == iId)
  {
    g_variant_builder_add(&stB, "{sv}", "label",
                          g_variant_new_string(bZh ? "退出 Afar" : "Quit Afar"));
  }
  return g_variant_builder_end(&stB);
}

static GVariant *af__menu_build_node(dm_in gint32 iId, dm_in gint32 iDepth,
                                     dm_in const af_menu_snap_st *pstSnap, dm_in bool_t bZh)
{
  GVariantBuilder stKids;
  GVariant *pProps = af__menu_item_dict(iId, pstSnap, bZh);
  gint32 iNextDepth = (iDepth < 0) ? -1 : (iDepth - 1);

  g_variant_builder_init(&stKids, G_VARIANT_TYPE("av"));
  if ((0 != iDepth) && (AF_MID_ROOT == iId))
  {
    static const gint32 k_aiTop[] = {AF_MID_STATUS,   AF_MID_SEP1,      AF_MID_CONTROLLER,
                                     AF_MID_SETUP,    AF_MID_PAIR,      AF_MID_ARRANGE,
                                     AF_MID_DISCONN,  AF_MID_SEP2,      AF_MID_AUTOSTART,
                                     AF_MID_LANG,     AF_MID_SEP3,      AF_MID_VERSION,
                                     AF_MID_QUIT};
    size_t i = 0u;
    for (i = 0u; i < (sizeof(k_aiTop) / sizeof(k_aiTop[0])); i++)
    {
      if ((AF_MID_DISCONN == k_aiTop[i]) && (!pstSnap->bShowing)) { continue; }
      g_variant_builder_add(&stKids, "v",
                            af__menu_build_node(k_aiTop[i], iNextDepth, pstSnap, bZh));
    }
  }
  else if ((0 != iDepth) && (AF_MID_LANG == iId))
  {
    g_variant_builder_add(&stKids, "v", af__menu_build_node(AF_MID_LANG_SYS, iNextDepth, pstSnap, bZh));
    g_variant_builder_add(&stKids, "v", af__menu_build_node(AF_MID_LANG_ZH, iNextDepth, pstSnap, bZh));
    g_variant_builder_add(&stKids, "v", af__menu_build_node(AF_MID_LANG_EN, iNextDepth, pstSnap, bZh));
  }
  return g_variant_new("(i@a{sv}@av)", iId, pProps, g_variant_builder_end(&stKids));
}

static void af__lin_open_controller(void)
{
  char acDataDir[AF_PATH_MAX];
  char acExe[AF_PATH_MAX];
  char acBin[AF_PATH_MAX];
  char acResp[128];
  char acBody[64];
  char *apcArgv[2];
  af_rt_ipc_req_st stReq;
  GSpawnFlags uFlags = G_SPAWN_DEFAULT;

  memset(acDataDir, 0, sizeof(acDataDir));
  if (DM_SUCCESS == af_plat_default_data_dir(acDataDir, sizeof(acDataDir)))
  {
    struct timespec stTs;
    uint64 u64Ms = (0 == clock_gettime(CLOCK_MONOTONIC, &stTs))
                       ? (((uint64)stTs.tv_sec * 1000ULL) + ((uint64)stTs.tv_nsec / 1000000ULL))
                       : 0ULL;
    (void)snprintf(acBody, sizeof(acBody), "{\"wake_tick_ms\":%llu}", (unsigned long long)u64Ms);
    memset(&stReq, 0, sizeof(stReq));
    stReq.pcDataDir = acDataDir;
    stReq.pcIpcName = "viewer";
    stReq.pcIface = "viewer.window_wake";
    stReq.u16OpID = AF_IPC_OP_VIEWER_WAKE;
    stReq.pcJsonBody = acBody;
    stReq.u32TimeoutMs = 800u;
    if (DM_SUCCESS == af_rt_ipc_call(&stReq, acResp, sizeof(acResp))) { return; }
  }
  acBin[0] = '\0';
  if (DM_SUCCESS == af_plat_exe_path(acExe, sizeof(acExe)))
  {
    char *pcSlash = strrchr(acExe, '/');
    if (NULL != pcSlash)
    {
      *pcSlash = '\0';
      (void)snprintf(acBin, sizeof(acBin), "%s/afar-viewer", acExe);
      if (0 != access(acBin, X_OK)) { acBin[0] = '\0'; }
    }
  }
  if (('\0' == acBin[0]) && (0 == access("/usr/bin/afar-viewer", X_OK)))
  {
    (void)snprintf(acBin, sizeof(acBin), "/usr/bin/afar-viewer");
  }
  if ('\0' == acBin[0])
  {
    (void)snprintf(acBin, sizeof(acBin), "afar-viewer");
    uFlags = G_SPAWN_SEARCH_PATH;
  }
  apcArgv[0] = acBin;
  apcArgv[1] = NULL;
  (void)g_spawn_async(NULL, apcArgv, NULL, uFlags, NULL, NULL, NULL, NULL);
}

static void af__menu_dispatch_click(dm_in gint32 iId)
{
  if (AF_MID_CONTROLLER == iId) { af__lin_open_controller(); }
  else if (AF_MID_SETUP == iId) { af_lin_shell_post_action(AF_MENU_OPEN_SETUP, DM_FALSE, 0u); }
  else if (AF_MID_PAIR == iId) { af_lin_shell_post_action(AF_MENU_PAIR_NEW, DM_FALSE, 0u); }
  else if (AF_MID_ARRANGE == iId) { af_shell_arrange_show(DM_TRUE); }
  else if (AF_MID_DISCONN == iId) { af_lin_shell_post_action(AF_MENU_DISCONNECT, DM_FALSE, 0u); }
  else if (AF_MID_AUTOSTART == iId) { af__autostart_toggle(); }
  else if (AF_MID_LANG_SYS == iId) { af_shell_lang_set(""); }
  else if (AF_MID_LANG_ZH == iId) { af_shell_lang_set("zh"); }
  else if (AF_MID_LANG_EN == iId) { af_shell_lang_set("en"); }
  else if (AF_MID_QUIT == iId) { af_shell_menu_trigger_quit(); }
}

/* ============================ GDBus SNI & Menu 回调 ============================ */

static void af__sni_method_call(GDBusConnection *pConn, const gchar *pcSender,
                                const gchar *pcPath, const gchar *pcIface,
                                const gchar *pcMethod, GVariant *pParams,
                                GDBusMethodInvocation *pInv, gpointer pvUser)
{
  (void)pConn; (void)pcSender; (void)pcPath; (void)pcIface; (void)pParams; (void)pvUser;
  if (0 == strcmp(pcMethod, "Activate"))
  {
    af__lin_open_controller();
  }
  g_dbus_method_invocation_return_value(pInv, NULL);
}

static GVariant *af__sni_get_prop(GDBusConnection *pConn, const gchar *pcSender,
                                  const gchar *pcPath, const gchar *pcIface,
                                  const gchar *pcProp, GError **ppErr, gpointer pvUser)
{
  af_menu_snap_st stSnap;
  char acStatus[128];

  (void)pConn; (void)pcSender; (void)pcPath; (void)pcIface; (void)ppErr; (void)pvUser;
  if (0 == strcmp(pcProp, "Category")) { return g_variant_new_string("ApplicationStatus"); }
  if (0 == strcmp(pcProp, "Id")) { return g_variant_new_string("com.afar.agent"); }
  if (0 == strcmp(pcProp, "Title")) { return g_variant_new_string("Afar"); }
  if (0 == strcmp(pcProp, "Status")) { return g_variant_new_string("Active"); }
  if (0 == strcmp(pcProp, "IconName")) { return g_variant_new_string("com.afar.agent"); }
  if (0 == strcmp(pcProp, "Menu")) { return g_variant_new_object_path(AF_MENU_OBJ_PATH); }
  if (0 == strcmp(pcProp, "ItemIsMenu")) { return g_variant_new_boolean(FALSE); }
  if (0 == strcmp(pcProp, "ToolTip"))
  {
    GVariantBuilder stPix;
    af_lin_tray_get_snap(&stSnap);
    af__tr_status_line(stSnap.acStatusLine, af_shell_lang_is_zh(), acStatus, sizeof(acStatus));
    g_variant_builder_init(&stPix, G_VARIANT_TYPE("a(iiay)"));
    return g_variant_new("(s@a(iiay)ss)", "com.afar.agent", g_variant_builder_end(&stPix),
                         "Afar", acStatus);
  }
  return NULL;
}

static void af__menu_handle_event_group(GVariant *pParams, GDBusMethodInvocation *pInv)
{
  GVariantIter *pIter = NULL;
  GVariantBuilder stErrs;
  gint32 iId = 0;
  const gchar *pcEv = NULL;
  GVariant *pData = NULL;
  guint32 uTs = 0u;

  g_variant_get(pParams, "(a(isvu))", &pIter);
  while (g_variant_iter_next(pIter, "(i&svu)", &iId, &pcEv, &pData, &uTs))
  {
    if (NULL != pData) { g_variant_unref(pData); }
    if ((NULL != pcEv) && (0 == strcmp(pcEv, "clicked"))) { af__menu_dispatch_click(iId); }
  }
  g_variant_iter_free(pIter);
  g_variant_builder_init(&stErrs, G_VARIANT_TYPE("ai"));
  g_dbus_method_invocation_return_value(pInv, g_variant_new("(@ai)", g_variant_builder_end(&stErrs)));
}

static void af__menu_method_call(GDBusConnection *pConn, const gchar *pcSender,
                                 const gchar *pcPath, const gchar *pcIface,
                                 const gchar *pcMethod, GVariant *pParams,
                                 GDBusMethodInvocation *pInv, gpointer pvUser)
{
  af_menu_snap_st stSnap;
  bool_t bZh = af_shell_lang_is_zh();

  (void)pConn; (void)pcSender; (void)pcPath; (void)pcIface; (void)pvUser;
  af_lin_tray_get_snap(&stSnap);
  if (0 == strcmp(pcMethod, "GetLayout"))
  {
    gint32 iParent = 0;
    gint32 iDepth = -1;
    GVariant *pNames = NULL;
    GVariant *pLayout = NULL;
    g_variant_get(pParams, "(ii@as)", &iParent, &iDepth, &pNames);
    g_variant_unref(pNames);
    pLayout = af__menu_build_node(iParent, iDepth, &stSnap, bZh);
    g_dbus_method_invocation_return_value(pInv, g_variant_new("(u@(ia{sv}av))", g_u32MenuRev, pLayout));
  }
  else if (0 == strcmp(pcMethod, "GetGroupProperties"))
  {
    GVariantIter *pIter = NULL;
    GVariant *pNames = NULL;
    GVariantBuilder stOut;
    gint32 iId = 0;
    g_variant_get(pParams, "(ai@as)", &pIter, &pNames);
    g_variant_unref(pNames);
    g_variant_builder_init(&stOut, G_VARIANT_TYPE("a(ia{sv})"));
    while (g_variant_iter_next(pIter, "i", &iId))
    {
      g_variant_builder_add(&stOut, "(i@a{sv})", iId, af__menu_item_dict(iId, &stSnap, bZh));
    }
    g_variant_iter_free(pIter);
    g_dbus_method_invocation_return_value(pInv, g_variant_new("(@a(ia{sv}))", g_variant_builder_end(&stOut)));
  }
  else if (0 == strcmp(pcMethod, "Event"))
  {
    gint32 iId = 0;
    const gchar *pcEv = NULL;
    GVariant *pData = NULL;
    guint32 uTs = 0u;
    g_variant_get(pParams, "(i&svu)", &iId, &pcEv, &pData, &uTs);
    if (NULL != pData) { g_variant_unref(pData); }
    if ((NULL != pcEv) && (0 == strcmp(pcEv, "clicked"))) { af__menu_dispatch_click(iId); }
    g_dbus_method_invocation_return_value(pInv, NULL);
  }
  else if (0 == strcmp(pcMethod, "EventGroup")) { af__menu_handle_event_group(pParams, pInv); }
  else if (0 == strcmp(pcMethod, "AboutToShow"))
  {
    g_dbus_method_invocation_return_value(pInv, g_variant_new("(b)", FALSE));
  }
  else if (0 == strcmp(pcMethod, "AboutToShowGroup"))
  {
    GVariantBuilder stA;
    GVariantBuilder stB;
    g_variant_builder_init(&stA, G_VARIANT_TYPE("ai"));
    g_variant_builder_init(&stB, G_VARIANT_TYPE("ai"));
    g_dbus_method_invocation_return_value(
        pInv, g_variant_new("(@ai@ai)", g_variant_builder_end(&stA), g_variant_builder_end(&stB)));
  }
  else
  {
    g_dbus_method_invocation_return_value(pInv, g_variant_new("(v)", g_variant_new_string("")));
  }
}

static GVariant *af__menu_get_prop(GDBusConnection *pConn, const gchar *pcSender,
                                   const gchar *pcPath, const gchar *pcIface,
                                   const gchar *pcProp, GError **ppErr, gpointer pvUser)
{
  (void)pConn; (void)pcSender; (void)pcPath; (void)pcIface; (void)ppErr; (void)pvUser;
  if (0 == strcmp(pcProp, "Version")) { return g_variant_new_uint32(3u); }
  if (0 == strcmp(pcProp, "TextDirection")) { return g_variant_new_string("ltr"); }
  if (0 == strcmp(pcProp, "Status")) { return g_variant_new_string("normal"); }
  return NULL;
}

static const GDBusInterfaceVTable g_stSniVtbl = {af__sni_method_call, af__sni_get_prop, NULL, {0}};
static const GDBusInterfaceVTable g_stMenuVtbl = {af__menu_method_call, af__menu_get_prop, NULL, {0}};

static void af__register_with_watcher(GDBusConnection *pBus)
{
  const gchar *pcUnique = (NULL != pBus) ? g_dbus_connection_get_unique_name(pBus) : NULL;
  if ((NULL == pcUnique) || ('\0' == pcUnique[0])) { return; }
  g_dbus_connection_call(pBus, "org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher",
                         "org.kde.StatusNotifierWatcher", "RegisterStatusNotifierItem",
                         g_variant_new("(s)", pcUnique), NULL, G_DBUS_CALL_FLAGS_NONE, 2000, NULL,
                         NULL, NULL);
}

static void af__on_watcher_appeared(GDBusConnection *pConn, const gchar *pcName,
                                    const gchar *pcOwner, gpointer pvUser)
{
  (void)pcName; (void)pcOwner; (void)pvUser;
  af__register_with_watcher(pConn);
}

/* ============================ 对外公开与内部契约 ============================ */

void af_shell_menu_init(void)
{
  GError *pErr = NULL;
  GDBusConnection *pBus = NULL;
  bool_t bHasBus = DM_FALSE;
  bool_t bReady = DM_FALSE;

  (void)pthread_mutex_lock(&g_stTrayMtx);
  memset(&g_stTraySnap, 0, sizeof(g_stTraySnap));
  g_stTraySnap.bPermSc = DM_TRUE;
  g_stTraySnap.bPermAx = DM_TRUE;
  snprintf(g_stTraySnap.acStatusLine, sizeof(g_stTraySnap.acStatusLine), "已就绪，未连接");
  snprintf(g_stTraySnap.acVersion, sizeof(g_stTraySnap.acVersion), "%s", AF_VERSION);
  bHasBus = (NULL != g_pBus) ? DM_TRUE : DM_FALSE;
  (void)pthread_mutex_unlock(&g_stTrayMtx);

  if (bHasBus) { return; }
  pBus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &pErr);
  if (NULL != pErr) { g_error_free(pErr); }
  if (NULL == pBus) { return; }
  g_pSniInfo = g_dbus_node_info_new_for_xml(g_acSniXml, NULL);
  g_pMenuInfo = g_dbus_node_info_new_for_xml(g_acMenuXml, NULL);
  (void)pthread_mutex_lock(&g_stTrayMtx);
  g_pBus = pBus;
  (void)pthread_mutex_unlock(&g_stTrayMtx);
  if ((NULL == g_pSniInfo) || (NULL == g_pMenuInfo)) { af_shell_menu_destroy(); return; }
  g_uSniRegId = g_dbus_connection_register_object(pBus, AF_SNI_OBJ_PATH,
                                                  g_pSniInfo->interfaces[0], &g_stSniVtbl, NULL,
                                                  NULL, NULL);
  g_uMenuRegId = g_dbus_connection_register_object(pBus, AF_MENU_OBJ_PATH,
                                                   g_pMenuInfo->interfaces[0], &g_stMenuVtbl, NULL,
                                                   NULL, NULL);
  bReady = ((0u != g_uSniRegId) && (0u != g_uMenuRegId)) ? DM_TRUE : DM_FALSE;
  (void)pthread_mutex_lock(&g_stTrayMtx);
  g_bTrayReady = bReady;
  (void)pthread_mutex_unlock(&g_stTrayMtx);
  if (bReady)
  {
    g_uWatchId = g_bus_watch_name_on_connection(pBus, "org.kde.StatusNotifierWatcher",
                                                G_BUS_NAME_WATCHER_FLAGS_NONE,
                                                af__on_watcher_appeared, NULL, NULL, NULL);
    af__register_with_watcher(pBus);
  }
}

static gboolean af__menu_emit_idle(gpointer pvData)
{
  (void)pvData;
  af__tray_emit_updates();
  return G_SOURCE_REMOVE;
}

static void af__tray_schedule_emit(void)
{
  bool_t bEmit = DM_FALSE;

  (void)pthread_mutex_lock(&g_stTrayMtx);
  bEmit = (g_bTrayReady && (NULL != g_pBus)) ? DM_TRUE : DM_FALSE;
  (void)pthread_mutex_unlock(&g_stTrayMtx);
  if (bEmit) { (void)g_idle_add(af__menu_emit_idle, NULL); }
}

void af_shell_menu_update(dm_in const af_menu_snap_st *pstSnap)
{
  if (NULL == pstSnap) { return; }
  (void)pthread_mutex_lock(&g_stTrayMtx);
  g_stTraySnap = *pstSnap;
  (void)pthread_mutex_unlock(&g_stTrayMtx);
  af__tray_schedule_emit();
}

void af_shell_menu_destroy(void)
{
  GDBusConnection *pBus = NULL;

  (void)pthread_mutex_lock(&g_stTrayMtx);
  g_bTrayReady = DM_FALSE; pBus = g_pBus; g_pBus = NULL;
  (void)pthread_mutex_unlock(&g_stTrayMtx);
  if (0u != g_uWatchId) { g_bus_unwatch_name(g_uWatchId); g_uWatchId = 0u; }
  if ((NULL != pBus) && (0u != g_uMenuRegId)) { (void)g_dbus_connection_unregister_object(pBus, g_uMenuRegId); g_uMenuRegId = 0u; }
  if ((NULL != pBus) && (0u != g_uSniRegId)) { (void)g_dbus_connection_unregister_object(pBus, g_uSniRegId); g_uSniRegId = 0u; }
  if (NULL != g_pMenuInfo) { g_dbus_node_info_unref(g_pMenuInfo); g_pMenuInfo = NULL; }
  if (NULL != g_pSniInfo) { g_dbus_node_info_unref(g_pSniInfo); g_pSniInfo = NULL; }
  if (NULL != pBus) { g_object_unref(pBus); }
}

void af_shell_menu_trigger_quit(void) { af_lin_app_request_quit(); }

void af_shell_menu_refresh_lang(void)
{
  af__tray_schedule_emit();
  af_lin_win_on_lang_changed();
  af_lin_arrange_on_lang_changed();
}

void af_lin_tray_notify(dm_in const char *pcTitle, dm_in const char *pcBody,
                        dm_in const char *pcTag)
{
  GDBusConnection *pBus = af__tray_get_bus_ref(NULL);
  GVariantBuilder stAct;
  GVariantBuilder stHints;

  (void)pcTag;
  if (NULL == pBus) { pBus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL); }
  if (NULL == pBus) { return; }
  g_variant_builder_init(&stAct, G_VARIANT_TYPE("as"));
  g_variant_builder_init(&stHints, G_VARIANT_TYPE("a{sv}"));
  g_dbus_connection_call(
      pBus, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
      "org.freedesktop.Notifications", "Notify",
      g_variant_new("(susss@as@a{sv}i)", "Afar", (guint32)0u, "com.afar.agent",
                    (NULL != pcTitle) ? pcTitle : "Afar", (NULL != pcBody) ? pcBody : "",
                    g_variant_builder_end(&stAct), g_variant_builder_end(&stHints), (gint32)5000),
      NULL, G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL, NULL);
  g_object_unref(pBus);
}

void af_lin_tray_get_snap(dm_out af_menu_snap_st *pstOut)
{
  if (NULL == pstOut) { return; }
  (void)pthread_mutex_lock(&g_stTrayMtx);
  *pstOut = g_stTraySnap;
  (void)pthread_mutex_unlock(&g_stTrayMtx);
}
