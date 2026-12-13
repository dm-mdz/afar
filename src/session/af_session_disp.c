/**
 ******************************************************************************
 * @file    af_session_disp.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   af_session 双屏并存与布局 HTTPS 路由（/displays, /displays/layout）及 /status、菜单摘要。
 ******************************************************************************
 */

#define _DARWIN_C_SOURCE
#define DM_LOG_MOD "session"

#include "af_session_internal.h"

#include <stdio.h>
#include <string.h>

typedef struct af__ses_disp_ctx
{
  uint64 u64ReplyId;
} af__ses_disp_ctx_st;

static char *af__disp_snap_to_http_json(dm_in const af_layout_snap_st *pstSnap)
{
  yyjson_mut_doc *pstDoc = yyjson_mut_doc_new(dm_json_alc());
  yyjson_mut_val *pstRoot = NULL;
  yyjson_mut_val *pstArr = NULL;
  char *pcJson = NULL;
  uint32 i = 0u;

  if (NULL == pstDoc)
  {
    return NULL;
  }
  pstRoot = yyjson_mut_obj(pstDoc);
  yyjson_mut_doc_set_root(pstDoc, pstRoot);
  yyjson_mut_obj_add_uint(pstDoc, pstRoot, "gen", pstSnap->u32Gen);
  yyjson_mut_obj_add_str(pstDoc, pstRoot, "mode",
                         ('\0' != pstSnap->acMode[0]) ? pstSnap->acMode : "idle");
  yyjson_mut_obj_add_bool(pstDoc, pstRoot, "mirrored", pstSnap->bMirrored ? true : false);
  yyjson_mut_obj_add_str(pstDoc, pstRoot, "combo_key", pstSnap->acComboKey);
  pstArr = yyjson_mut_arr(pstDoc);
  for (i = 0u; (i < pstSnap->u32Count) && (i < AF_LAYOUT_MAX); i++)
  {
    const af_layout_item_st *pstIt = &pstSnap->astItems[i];
    yyjson_mut_val *pstO = yyjson_mut_obj(pstDoc);
    yyjson_mut_obj_add_str(pstDoc, pstO, "key", pstIt->acKey);
    yyjson_mut_obj_add_str(pstDoc, pstO, "name", pstIt->acName);
    yyjson_mut_obj_add_str(pstDoc, pstO, "role", af_disp_layout_role_str(pstIt->eRole));
    yyjson_mut_obj_add_sint(pstDoc, pstO, "x", pstIt->i32X);
    yyjson_mut_obj_add_sint(pstDoc, pstO, "y", pstIt->i32Y);
    yyjson_mut_obj_add_uint(pstDoc, pstO, "w", pstIt->u32W);
    yyjson_mut_obj_add_uint(pstDoc, pstO, "h", pstIt->u32H);
    yyjson_mut_obj_add_bool(pstDoc, pstO, "main", pstIt->bMain ? true : false);
    yyjson_mut_arr_add_val(pstArr, pstO);
  }
  yyjson_mut_obj_add_val(pstDoc, pstRoot, "displays", pstArr);
  pcJson = yyjson_mut_write_opts(pstDoc, 0, dm_json_alc(), NULL, NULL);
  yyjson_mut_doc_free(pstDoc);
  return pcJson;
}

static void af__ses_disp_send_err(dm_in uint64 u64ReplyId, dm_in int iStatus)
{
  if (DM_INVALID == iStatus)
  {
    af_https_send_err(u64ReplyId, 400u, "bad_request", "请求参数无效");
  }
  else if (AF_ERR_LAYOUT_SINGLE == iStatus)
  {
    af_https_send_err(u64ReplyId, 409u, "layout_single", "当前仅有单台显示器在线");
  }
  else if ((AF_ERR_LAYOUT_BUSY == iStatus) || (DM_BUSY == iStatus))
  {
    af_https_send_err(u64ReplyId, 409u, "layout_busy", "显示调整进行中，请稍候重试");
  }
  else if (DM_SHUTTING_DOWN == iStatus)
  {
    af_https_send_err(u64ReplyId, 503u, "draining", "服务正在关闭");
  }
  else
  {
    af_https_send_err(u64ReplyId, 500u, "layout_failed", "应用显示器布局失败");
  }
}

static bool_t af__ses_disp_check_owner(dm_in const af_device_st *pstDev)
{
  af_ev_stream_st stStrm;
  af_sc_snap_st stSc;

  if (af_ses_direct_is_active())
  {
    af_ses_direct_get_active(&stStrm, NULL, 0u);
    if (('\0' != stStrm.acDevId[0]) && (0 != strcmp(pstDev->acId, stStrm.acDevId)))
    {
      return DM_FALSE;
    }
    return DM_TRUE;
  }
  af_sidecar_get_snap(&stSc);
  if ((AF_SC_SHOWING == stSc.eState) && ('\0' != stSc.acShowing[0]))
  {
    if ('\0' != pstDev->acSidecarName[0])
    {
      return (0 == strcmp(pstDev->acSidecarName, stSc.acShowing)) ? DM_TRUE : DM_FALSE;
    }
    if (af_auth_other_owns_sidecar(pstDev->acId, stSc.acShowing))
    {
      return DM_FALSE;
    }
  }
  return DM_TRUE;
}

static bool_t af__ses_disp_parse_items(dm_in yyjson_val *pstArr,
                                       dm_out af_layout_apply_req_st *pstReq)
{
  size_t uIdx = 0u;
  size_t uMax = 0u;
  yyjson_val *pstIt = NULL;

  if ((!yyjson_is_arr(pstArr)) || (yyjson_arr_size(pstArr) > AF_LAYOUT_MAX))
  {
    return DM_FALSE;
  }
  yyjson_arr_foreach(pstArr, uIdx, uMax, pstIt)
  {
    yyjson_val *pstK = NULL;
    yyjson_val *pstX = NULL;
    yyjson_val *pstY = NULL;
    yyjson_val *pstM = NULL;
    const char *pcK = NULL;
    af_layout_item_st *pstDst = NULL;
    if (!yyjson_is_obj(pstIt))
    {
      return DM_FALSE;
    }
    pstK = yyjson_obj_get(pstIt, "key");
    pstX = yyjson_obj_get(pstIt, "x");
    pstY = yyjson_obj_get(pstIt, "y");
    pstM = yyjson_obj_get(pstIt, "main");
    if ((!yyjson_is_str(pstK)) || (!yyjson_is_int(pstX)) || (!yyjson_is_int(pstY)))
    {
      return DM_FALSE;
    }
    if ((NULL != pstM) && (!yyjson_is_null(pstM)) && (!yyjson_is_bool(pstM)))
    {
      return DM_FALSE;
    }
    pcK = yyjson_get_str(pstK);
    if ((NULL == pcK) || ('\0' == pcK[0]))
    {
      return DM_FALSE;
    }
    pstDst = &pstReq->astItems[pstReq->u32Count++];
    snprintf(pstDst->acKey, sizeof(pstDst->acKey), "%s", pcK);
    pstDst->i32X = (int32)yyjson_get_sint(pstX);
    pstDst->i32Y = (int32)yyjson_get_sint(pstY);
    pstDst->bMain = (yyjson_is_bool(pstM) && yyjson_get_bool(pstM)) ? DM_TRUE : DM_FALSE;
  }
  return DM_TRUE;
}

static bool_t af__ses_disp_parse_req(dm_in yyjson_val *pstRoot,
                                     dm_out af_layout_apply_req_st *pstReq)
{
  yyjson_val *pstV = NULL;

  memset(pstReq, 0, sizeof(*pstReq));
  pstV = yyjson_obj_get(pstRoot, "unmirror");
  if ((NULL != pstV) && (!yyjson_is_null(pstV)))
  {
    if (!yyjson_is_bool(pstV))
    {
      return DM_FALSE;
    }
    pstReq->bUnmirror = yyjson_get_bool(pstV) ? DM_TRUE : DM_FALSE;
  }
  pstV = yyjson_obj_get(pstRoot, "mirror");
  if ((NULL != pstV) && (!yyjson_is_null(pstV)))
  {
    if (!yyjson_is_bool(pstV))
    {
      return DM_FALSE;
    }
    pstReq->bMirror = yyjson_get_bool(pstV) ? DM_TRUE : DM_FALSE;
  }
  if (pstReq->bMirror && pstReq->bUnmirror)
  {
    return DM_FALSE;
  }
  pstV = yyjson_obj_get(pstRoot, "main_key");
  if ((NULL != pstV) && (!yyjson_is_null(pstV)))
  {
    if (!yyjson_is_str(pstV))
    {
      return DM_FALSE;
    }
    snprintf(pstReq->acMainKey, sizeof(pstReq->acMainKey), "%s", yyjson_get_str(pstV));
  }
  pstV = yyjson_obj_get(pstRoot, "items");
  if ((NULL != pstV) && (!yyjson_is_null(pstV)))
  {
    if (!af__ses_disp_parse_items(pstV, pstReq))
    {
      return DM_FALSE;
    }
  }
  if ((!pstReq->bUnmirror) && (!pstReq->bMirror) && ('\0' == pstReq->acMainKey[0]) &&
      (0u == pstReq->u32Count))
  {
    return DM_FALSE;
  }
  return DM_TRUE;
}

static void af__ses_disp_apply_cb(dm_in int iStatus, dm_in const af_layout_snap_st *pstAfter,
                                  dm_io void *pvCtx)
{
  af__ses_disp_ctx_st *pstCtx = (af__ses_disp_ctx_st *)pvCtx;
  uint64 u64Rid = (NULL != pstCtx) ? pstCtx->u64ReplyId : 0u;

  if (NULL != pstCtx)
  {
    dm_free_tag(pstCtx);
  }
  if (0u == u64Rid)
  {
    return;
  }
  if ((DM_SUCCESS == iStatus) && (NULL != pstAfter))
  {
    char *pcJson = af__disp_snap_to_http_json(pstAfter);
    if (NULL != pcJson)
    {
      af_https_send_ok(u64Rid, pcJson);
      dm_free_tag(pcJson);
      return;
    }
    af_https_send_err(u64Rid, 500u, "internal", "序列化响应失败");
    return;
  }
  af__ses_disp_send_err(u64Rid, iStatus);
}

static void af__on_get_displays(dm_in const af_https_msg_st *pstMsg)
{
  af_device_st stDev;
  af_layout_snap_st stSnap;
  char *pcJson = NULL;

  if (!af_auth_check_https(pstMsg, &stDev))
  {
    return;
  }
  af_display_get_layout_snap(&stSnap);
  pcJson = af__disp_snap_to_http_json(&stSnap);
  if (NULL == pcJson)
  {
    af_https_send_err(pstMsg->u64ReplyId, 500u, "internal", "内存不足");
    return;
  }
  af_https_send_ok(pstMsg->u64ReplyId, pcJson);
  dm_free_tag(pcJson);
}

static void af__on_post_displays_layout(dm_in const af_https_msg_st *pstMsg)
{
  af_device_st stDev;
  yyjson_doc *pstDoc = NULL;
  af_layout_apply_req_st stReq;
  af__ses_disp_ctx_st *pstCtx = NULL;
  int iRc = DM_SUCCESS;

  if (g_stAfSes.bDraining)
  {
    af_https_send_err(pstMsg->u64ReplyId, 503u, "draining", "服务正在关闭");
    return;
  }
  if (!af_auth_check_https(pstMsg, &stDev))
  {
    return;
  }
  if (!af__ses_disp_check_owner(&stDev))
  {
    af_https_send_err(pstMsg->u64ReplyId, 403u, "forbidden", "无权修改其他活跃设备的显示布局");
    return;
  }
  if (DM_SUCCESS != af_ses_read_json_obj(pstMsg, DM_FALSE, &pstDoc))
  {
    return;
  }
  if (!af__ses_disp_parse_req(yyjson_doc_get_root(pstDoc), &stReq))
  {
    yyjson_doc_free(pstDoc);
    af_https_send_err(pstMsg->u64ReplyId, 400u, "bad_request", "布局请求参数无效");
    return;
  }
  yyjson_doc_free(pstDoc);
  pstCtx = (af__ses_disp_ctx_st *)dm_calloc_tag(1u, sizeof(*pstCtx), AF_SES_TAG_JOB);
  if (NULL == pstCtx)
  {
    af_https_send_err(pstMsg->u64ReplyId, 500u, "internal", "内存不足");
    return;
  }
  pstCtx->u64ReplyId = pstMsg->u64ReplyId;
  iRc = af_display_apply_layout_async(&stReq, af__ses_disp_apply_cb, pstCtx);
  if (DM_SUCCESS != iRc)
  {
    dm_free_tag(pstCtx);
    af__ses_disp_send_err(pstMsg->u64ReplyId, iRc);
  }
}

void af_session_disp_append_status(dm_io yyjson_mut_doc *pstDoc, dm_io yyjson_mut_val *pstObj)
{
  af_layout_snap_st stSnap;
  const char *pcMainRole = "";
  uint32 i = 0u;

  if ((NULL == pstDoc) || (NULL == pstObj))
  {
    return;
  }
  af_display_get_layout_snap(&stSnap);
  for (i = 0u; (i < stSnap.u32Count) && (i < AF_LAYOUT_MAX); i++)
  {
    if (stSnap.astItems[i].bMain)
    {
      pcMainRole = af_disp_layout_role_str(stSnap.astItems[i].eRole);
      break;
    }
  }
  yyjson_mut_obj_add_uint(pstDoc, pstObj, "display_count", stSnap.u32Count);
  yyjson_mut_obj_add_bool(pstDoc, pstObj, "display_mirrored", stSnap.bMirrored ? true : false);
  yyjson_mut_obj_add_str(pstDoc, pstObj, "display_main_role", pcMainRole);
  yyjson_mut_obj_add_str(pstDoc, pstObj, "ipad_side", af_disp_layout_ipad_side(&stSnap));
}

void af_session_disp_fill_menu(dm_io af_menu_snap_st *pstSnap)
{
  af_layout_snap_st stCur;
  uint32 u32Cnt = 0u;
  uint32 i = 0u;

  if (NULL == pstSnap)
  {
    return;
  }
  af_display_get_layout_snap(&stCur);
  pstSnap->bDispMirrored = stCur.bMirrored;
  u32Cnt = (stCur.u32Count < AF_MENU_DISP_MAX) ? stCur.u32Count : AF_MENU_DISP_MAX;
  pstSnap->u32DispCnt = u32Cnt;
  for (i = 0u; i < u32Cnt; i++)
  {
    snprintf(pstSnap->astDisps[i].acKey, sizeof(pstSnap->astDisps[i].acKey), "%s",
             stCur.astItems[i].acKey);
    snprintf(pstSnap->astDisps[i].acName, sizeof(pstSnap->astDisps[i].acName), "%s",
             stCur.astItems[i].acName);
    pstSnap->astDisps[i].bMain = stCur.astItems[i].bMain;
  }
}

typedef struct af__ses_defmode_ctx
{
  uint64 u64ReplyId;
  char acMode[16];
} af__ses_defmode_ctx_st;

static void af__ses_defmode_send_ok(dm_in uint64 u64ReplyId, dm_in const char *pcMode)
{
  char acResp[96];

  snprintf(acResp, sizeof(acResp), "{\"ok\":true,\"default_display_mode\":\"%s\"}",
           (NULL != pcMode) ? pcMode : "extend");
  af_https_send_ok(u64ReplyId, acResp);
}

static void af__ses_defmode_save_cb(dm_in int iStatus, dm_io void *pvCtx)
{
  af__ses_defmode_ctx_st *pstCtx = (af__ses_defmode_ctx_st *)pvCtx;
  uint64 u64Rid = pstCtx->u64ReplyId;
  char acMode[16];

  snprintf(acMode, sizeof(acMode), "%s", pstCtx->acMode);
  dm_free_tag(pstCtx);
  af_ses_save_inflight_dec();
  if (DM_SUCCESS == iStatus)
  {
    af__ses_defmode_send_ok(u64Rid, acMode);
  }
  else
  {
    af_https_send_err(u64Rid, 500u, "internal", "状态保存失败");
  }
}

static void af__on_post_default_mode(dm_in const af_https_msg_st *pstMsg)
{
  af_device_st stDev;
  yyjson_doc *pstDoc = NULL;
  yyjson_val *pstMode = NULL;
  const char *pcMode = NULL;
  af__ses_defmode_ctx_st *pstCtx = NULL;
  char acMode[16];

  if (g_stAfSes.bDraining)
  {
    af_https_send_err(pstMsg->u64ReplyId, 503u, "draining", "服务正在关闭");
    return;
  }
  if (!af_auth_check_https(pstMsg, &stDev))
  {
    return;
  }
  if (DM_SUCCESS != af_ses_read_json_obj(pstMsg, DM_FALSE, &pstDoc))
  {
    return;
  }
  pstMode = yyjson_obj_get(yyjson_doc_get_root(pstDoc), "mode");
  pcMode = yyjson_is_str(pstMode) ? yyjson_get_str(pstMode) : NULL;
  if (DM_SUCCESS != af_store_set_default_display_mode(pcMode))
  {
    yyjson_doc_free(pstDoc);
    af_https_send_err(pstMsg->u64ReplyId, 400u, "bad_request", "默认显示方式仅支持 extend 或 mirror");
    return;
  }
  snprintf(acMode, sizeof(acMode), "%s", af_store_default_display_mode());
  yyjson_doc_free(pstDoc);
  pstCtx = (af__ses_defmode_ctx_st *)dm_calloc_tag(1u, sizeof(*pstCtx), AF_SES_TAG_SAVE);
  if (NULL != pstCtx)
  {
    pstCtx->u64ReplyId = pstMsg->u64ReplyId;
    snprintf(pstCtx->acMode, sizeof(pstCtx->acMode), "%s", acMode);
    af_ses_save_inflight_inc();
    if (DM_SUCCESS == af_store_save_async(af__ses_defmode_save_cb, pstCtx))
    {
      return;
    }
    af_ses_save_inflight_dec();
    dm_free_tag(pstCtx);
  }
  af__ses_defmode_send_ok(pstMsg->u64ReplyId, acMode);
}

int af_ses_disp_register(void)
{
  if ((DM_SUCCESS != af_https_route_exact("GET", "/displays", af__on_get_displays)) ||
      (DM_SUCCESS != af_https_route_exact("POST", "/displays/layout", af__on_post_displays_layout)) ||
      (DM_SUCCESS != af_https_route_exact("POST", "/display/default-mode", af__on_post_default_mode)))
  {
    return DM_FAILD;
  }
  return DM_SUCCESS;
}

void af_ses_disp_drain(void) {}
