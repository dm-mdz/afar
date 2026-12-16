/**
 ******************************************************************************
 * @file    af_auth_unlock.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   af_auth 经真实密码鉴权的 POST /unlock 路由实现（防爆破、敏感内存擦零与脱敏日志）。
 ******************************************************************************
 */

#define DM_LOG_MOD "auth"

#include "af_auth_internal.h"
#include "base/af_json.h"
#include <dm/log.h>
#include <dm/mem.h>

#include <string.h>

typedef struct af__unlock_job
{
  uint64 u64ReplyId;
  uint64 u64StartMs;
  char acPass[257];
  int iRc;
} af__unlock_job_st;

static void af__unlock_work(dm_io void *pvArg)
{
  af__unlock_job_st *pstJob = (af__unlock_job_st *)pvArg;
  af_auth_unlock_fn pfUnlock =
      (NULL != g_stAfAuth.pfUnlock) ? g_stAfAuth.pfUnlock : af_plat_unlock_session;

  pstJob->iRc = pfUnlock(pstJob->acPass);
  dm_mem_zeroize(pstJob->acPass, sizeof(pstJob->acPass));
}

static void af__unlock_after(dm_io void *pvArg, dm_in int iStatus)
{
  af__unlock_job_st *pstJob = (af__unlock_job_st *)pvArg;
  uint64 u64Rid = pstJob->u64ReplyId;
  uint64 u64Now = af_auth_now_ms();
  uint64 u64Cost = (u64Now >= pstJob->u64StartMs) ? (u64Now - pstJob->u64StartMs) : 0ULL;
  int iRc = pstJob->iRc;

  dm_mem_zeroize(pstJob->acPass, sizeof(pstJob->acPass));
  dm_free_tag(pstJob);

  if (0 != iStatus)
  {
    DM_LOG_WARN("unlock aborted: status=%d cost=%llums", iStatus, (unsigned long long)u64Cost);
    af_https_send_err(u64Rid, 500u, "unlock_failed", "服务正在退出");
    af_auth_inflight_dec();
    return;
  }
  if (DM_SUCCESS == iRc)
  {
    g_stAfAuth.u32PwFails = 0u;
    g_stAfAuth.u64PwLockedUntilMs = 0u;
    DM_LOG_INFO("unlock ok: rc=%d cost=%llums", iRc, (unsigned long long)u64Cost);
    af_https_send_ok(u64Rid, "{\"ok\":true,\"stage\":\"started\"}");
    af_auth_inflight_dec();
    return;
  }
  if (AF_ERR_WRONG_PW == iRc)
  {
    if ((g_stAfAuth.u32PwFails >= AF_PW_MAX_TRY) && (0u == g_stAfAuth.u64PwLockedUntilMs))
    {
      g_stAfAuth.u64PwLockedUntilMs = u64Now + AF_PW_LOCK_MS;
    }
    DM_LOG_WARN("unlock denied: rc=%d cost=%llums", iRc, (unsigned long long)u64Cost);
    af_https_send_err(u64Rid, 403u, "wrong_password", "密码不对");
    af_auth_inflight_dec();
    return;
  }
  if (DM_UNSUPPORTED == iRc)
  {
    if (g_stAfAuth.u32PwFails > 0u)
    {
      g_stAfAuth.u32PwFails--;
    }
    DM_LOG_INFO("unlock unsupported: rc=%d cost=%llums", iRc, (unsigned long long)u64Cost);
    af_https_send_err(u64Rid, 501u, "unsupported", "当前平台不支持直接解锁");
    af_auth_inflight_dec();
    return;
  }
  DM_LOG_WARN("unlock failed: rc=%d cost=%llums", iRc, (unsigned long long)u64Cost);
  af_https_send_err(u64Rid, 500u, "unlock_failed", "解锁失败，请在电脑上手动解锁");
  af_auth_inflight_dec();
}

static bool_t af__unlock_check_rate(dm_in uint64 u64ReplyId, dm_in uint64 u64Now)
{
  if (0u != g_stAfAuth.u64PwLockedUntilMs)
  {
    if (u64Now < g_stAfAuth.u64PwLockedUntilMs)
    {
      af_https_send_err(u64ReplyId, 429u, "locked", "密码试错次数太多，请 1 分钟后再试");
      return DM_FALSE;
    }
    g_stAfAuth.u32PwFails = 0u;
    g_stAfAuth.u64PwLockedUntilMs = 0u;
  }
  if (g_stAfAuth.u32PwFails >= AF_PW_MAX_TRY)
  {
    g_stAfAuth.u64PwLockedUntilMs = u64Now + AF_PW_LOCK_MS;
    af_https_send_err(u64ReplyId, 429u, "locked", "密码试错次数太多，请 1 分钟后再试");
    return DM_FALSE;
  }
  return DM_TRUE;
}

void af_auth_on_unlock(dm_in const af_https_msg_st *pstMsg)
{
  af_device_st stDev;
  uint64 u64Now = af_auth_now_ms();
  int iErr = 0;
  yyjson_doc *pstDoc = NULL;
  yyjson_val *pstPw = NULL;
  const char *pcPw = NULL;
  size_t uPwLen = 0u;
  af__unlock_job_st *pstJob = NULL;

  if (g_stAfAuth.bDraining)
  {
    af_https_send_err(pstMsg->u64ReplyId, 503u, "draining", "服务正在关闭");
    return;
  }
  if (!af_auth_check_https(pstMsg, &stDev))
  {
    return;
  }
  if (!af__unlock_check_rate(pstMsg->u64ReplyId, u64Now))
  {
    return;
  }
  pstDoc = af_json_read_sensitive((const char *)pstMsg->pu8Body, pstMsg->u32BodyLen, 65536u, &iErr);
  pstPw = (NULL != pstDoc) ? yyjson_obj_get(yyjson_doc_get_root(pstDoc), "password") : NULL;
  pcPw = yyjson_get_str(pstPw);
  uPwLen = (NULL != pcPw) ? yyjson_get_len(pstPw) : 0u;
  if ((NULL == pcPw) || (0u == uPwLen) || (uPwLen > 256u))
  {
    if (NULL != pstDoc)
    {
      yyjson_doc_free(pstDoc);
    }
    af_https_send_err(pstMsg->u64ReplyId, 400u, "bad_request", "密码长度无效");
    return;
  }
  pstJob = (af__unlock_job_st *)dm_calloc_tag(1u, sizeof(*pstJob), AF_TAG_SECRET);
  if (NULL == pstJob)
  {
    yyjson_doc_free(pstDoc);
    af_https_send_err(pstMsg->u64ReplyId, 500u, "unlock_failed", "内存不足");
    return;
  }
  pstJob->u64ReplyId = pstMsg->u64ReplyId;
  pstJob->u64StartMs = u64Now;
  memcpy(pstJob->acPass, pcPw, uPwLen);
  pstJob->acPass[uPwLen] = '\0';
  yyjson_doc_free(pstDoc);

  g_stAfAuth.u32PwFails++;
  af_auth_inflight_inc();
  if (DM_SUCCESS != af_rt_pool_submit(AF_LANE_DEFAULT, af__unlock_work, af__unlock_after, pstJob))
  {
    if (g_stAfAuth.u32PwFails > 0u)
    {
      g_stAfAuth.u32PwFails--;
    }
    af_auth_inflight_dec();
    dm_mem_zeroize(pstJob->acPass, sizeof(pstJob->acPass));
    dm_free_tag(pstJob);
    af_https_send_err(pstMsg->u64ReplyId, 500u, "unlock_failed", "系统繁忙");
  }
}
