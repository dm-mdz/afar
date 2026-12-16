/**
 ******************************************************************************
 * @file    af_session_clip.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AF-064 会话层剪贴板图片接收路由（POST /clipboard/image）与异步工作线程调度。
 ******************************************************************************
 */

#define DM_LOG_MOD "session"

#include "af_session_internal.h"

#include <string.h>

#define AF_SES_CLIP_PNG_MIN 24u
#define AF_SES_CLIP_PNG_MAX (10u * 1024u * 1024u)

typedef struct af__clip_job
{
  uint64 u64ReplyId;
  uint64 u64StartMs;
  uint8 *pu8Png;
  uint32 u32Len;
  int iClipRc;
} af__clip_job_st;

static bool_t af__clip_has_png_magic(dm_in const uint8 *pu8Body, dm_in uint32 u32Len)
{
  static const uint8 au8Sig[8] = {0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au};

  if ((NULL == pu8Body) || (u32Len < AF_SES_CLIP_PNG_MIN) || (u32Len > AF_SES_CLIP_PNG_MAX))
  {
    return DM_FALSE;
  }
  return (0 == memcmp(pu8Body, au8Sig, sizeof(au8Sig))) ? DM_TRUE : DM_FALSE;
}

static void af__clip_work(dm_io void *pvArg)
{
  af__clip_job_st *pstJob = (af__clip_job_st *)pvArg;

  if ((NULL == pstJob) || (NULL == pstJob->pu8Png))
  {
    return;
  }
  pstJob->iClipRc = af_plat_clipboard_set_png(pstJob->pu8Png, pstJob->u32Len);
}

static void af__clip_after(dm_io void *pvArg, dm_in int iStatus)
{
  af__clip_job_st *pstJob = (af__clip_job_st *)pvArg;
  uint64 u64Rid = 0u;
  uint64 u64ElapsedMs = 0u;
  uint32 u32Len = 0u;
  uint16 u16Http = 500u;
  int iClipRc = DM_IO;

  if (NULL != pstJob)
  {
    uint64 u64Now = af_ses_now_ms();
    u64Rid = pstJob->u64ReplyId;
    u32Len = pstJob->u32Len;
    iClipRc = pstJob->iClipRc;
    u64ElapsedMs = (u64Now >= pstJob->u64StartMs) ? (u64Now - pstJob->u64StartMs) : 0u;
    if (NULL != pstJob->pu8Png)
    {
      dm_free_tag(pstJob->pu8Png);
    }
    dm_free_tag(pstJob);
  }
  if (g_stAfSes.u32InflightClip > 0u)
  {
    g_stAfSes.u32InflightClip--;
  }
  if (0u != u64Rid)
  {
    if (g_stAfSes.bDraining)
    {
      u16Http = 503u;
      af_https_send_err(u64Rid, 503u, "draining", "服务正在关闭");
    }
    else if ((DM_SUCCESS == iStatus) && (DM_SUCCESS == iClipRc))
    {
      u16Http = 200u;
      af_https_send_ok(u64Rid, "{\"ok\":true}");
    }
    else if ((DM_SUCCESS == iStatus) && (DM_INVALID == iClipRc))
    {
      u16Http = 400u;
      af_https_send_err(u64Rid, 400u, "bad_request", "无效的图片数据");
    }
    else
    {
      u16Http = 500u;
      af_https_send_err(u64Rid, 500u, "internal", "写入电脑剪贴板失败");
    }
    if (200u == u16Http)
    {
      DM_LOG_INFO("clipboard image ok: bytes=%u elapsed=%llums rc=%d http=%u", (unsigned)u32Len,
                  (unsigned long long)u64ElapsedMs, iClipRc, (unsigned)u16Http);
    }
    else
    {
      DM_LOG_WARN("clipboard image failed: bytes=%u elapsed=%llums status=%d rc=%d http=%u",
                  (unsigned)u32Len, (unsigned long long)u64ElapsedMs, iStatus, iClipRc,
                  (unsigned)u16Http);
    }
  }
  af_ses_drain_check();
}

static void af__on_post_clipboard_image(dm_in const af_https_msg_st *pstMsg)
{
  af_device_st stDev;
  af__clip_job_st *pstJob = NULL;
  uint8 *pu8Copy = NULL;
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
  if (!af__clip_has_png_magic(pstMsg->pu8Body, pstMsg->u32BodyLen))
  {
    DM_LOG_WARN("clipboard image rejected: invalid png bytes=%u http=400",
                (unsigned)pstMsg->u32BodyLen);
    af_https_send_err(pstMsg->u64ReplyId, 400u, "bad_request", "无效的图片数据");
    return;
  }
  pstJob = (af__clip_job_st *)dm_calloc_tag(1u, sizeof(*pstJob), AF_SES_TAG_JOB);
  pu8Copy = (uint8 *)dm_malloc_tag(pstMsg->u32BodyLen, AF_SES_TAG_JOB);
  if ((NULL == pstJob) || (NULL == pu8Copy))
  {
    if (NULL != pu8Copy)
    {
      dm_free_tag(pu8Copy);
    }
    if (NULL != pstJob)
    {
      dm_free_tag(pstJob);
    }
    DM_LOG_WARN("clipboard image alloc failed: bytes=%u http=500", (unsigned)pstMsg->u32BodyLen);
    af_https_send_err(pstMsg->u64ReplyId, 500u, "internal", "写入电脑剪贴板失败");
    return;
  }
  memcpy(pu8Copy, pstMsg->pu8Body, pstMsg->u32BodyLen);
  pstJob->u64ReplyId = pstMsg->u64ReplyId;
  pstJob->u64StartMs = af_ses_now_ms();
  pstJob->pu8Png = pu8Copy;
  pstJob->u32Len = pstMsg->u32BodyLen;
  pstJob->iClipRc = DM_IO;
  g_stAfSes.u32InflightClip++;
  iRc = af_rt_pool_submit(AF_LANE_DEFAULT, af__clip_work, af__clip_after, pstJob);
  if (DM_SUCCESS != iRc)
  {
    if (g_stAfSes.u32InflightClip > 0u)
    {
      g_stAfSes.u32InflightClip--;
    }
    dm_free_tag(pu8Copy);
    dm_free_tag(pstJob);
    af_ses_drain_check();
    DM_LOG_WARN("clipboard image pool submit failed: bytes=%u rc=%d http=500",
                (unsigned)pstMsg->u32BodyLen, iRc);
    af_https_send_err(pstMsg->u64ReplyId, 500u, "internal", "写入电脑剪贴板失败");
  }
}

int af_ses_clip_register(void)
{
  return af_https_route_exact("POST", "/clipboard/image", af__on_post_clipboard_image);
}
