/**
 ******************************************************************************
 * @file    af_ipad_cards.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 端卡片 6 态判定树（Q1 在线与离线 5 分支 + 300s 宽限）、
 *          错误码/阶段文案映射、normalize_screen 与卡片排序/地址去重合并。
 *          纯 C11 无 OS 依赖、无全局可变状态，天然线程安全。
 ******************************************************************************
 */

#include "af_ipad_core.h"

#include <stdio.h>
#include <string.h>

#define AF_SCREEN_LONG_MIN  1500u
#define AF_SCREEN_LONG_MAX  4000u
#define AF_SCREEN_SHORT_MIN 1000u
#define AF_SCREEN_SHORT_MAX 3000u

static void af__copy_str(out char *pcDst, in size_t uCap, in const char *pcSrc)
{
  const char *pcText = (NULL != pcSrc) ? pcSrc : "";

  if ((NULL == pcDst) || (0u == uCap))
  {
    return;
  }
  (void)snprintf(pcDst, uCap, "%s", pcText);
  return;
}

void af_ipad_eval_online_card(in const char *pcMacState, in const char *pcShowing,
                              in bool bLocalPwSaved,
                              out af_ipad_card_state_et *peState,
                              out char *pcReason, in size_t uReasonCap,
                              out char *pcDetail, in size_t uDetailCap)
{
  const char *pcShowName = (NULL != pcShowing) ? pcShowing : "";

  /* Q1：未保存登录密码不阻断普通随航卡片在线可点，仅在后续远程解锁时返 no_password */
  (void)bLocalPwSaved;

  af__copy_str(pcReason, uReasonCap, "");
  if ((NULL != pcMacState) && (0 == strcmp(pcMacState, "showing")))
  {
    if (NULL != peState)
    {
      *peState = AF_CARD_SHOWING;
    }
    if ((NULL != pcDetail) && (uDetailCap > 0u))
    {
      (void)snprintf(pcDetail, uDetailCap, "正在显示到 %s", pcShowName);
    }
    return;
  }
  if ((NULL != pcMacState) && (0 == strcmp(pcMacState, "connecting")))
  {
    if (NULL != peState)
    {
      *peState = AF_CARD_CONNECTING;
    }
    af__copy_str(pcDetail, uDetailCap, "正在连接…");
    return;
  }
  if (NULL != peState)
  {
    *peState = AF_CARD_ONLINE;
  }
  af__copy_str(pcDetail, uDetailCap, "点一下开始使用");
  return;
}

void af_ipad_eval_offline_card(in bool bSshUp, in bool bFileVault, in bool bCanRemote,
                               in uint64_t u64AwaitSince, in uint64_t u64NowSec,
                               out af_ipad_card_state_et *peState,
                               out char *pcReason, in size_t uReasonCap,
                               out char *pcDetail, in size_t uDetailCap,
                               out bool *pbClearAwait)
{
  bool bAwaiting = (0u != u64AwaitSince);
  uint64_t u64Elapsed = (u64NowSec >= u64AwaitSince) ? (u64NowSec - u64AwaitSince) : 0u;
  bool bClear = (!bSshUp && bAwaiting && (u64Elapsed > AF_IPAD_AWAIT_GRACE_SEC));
  af_ipad_card_state_et eState = AF_CARD_OFFLINE;
  const char *pcRsn = "";
  const char *pcDet = "找不到这台 Mac（关机、断网或不在同一个网络）";

  if (bSshUp && bAwaiting)
  {
    eState = AF_CARD_ATTENTION;
    pcRsn = "needs_login";
    pcDet = "磁盘已解锁，请在 Mac 上登录一次";
  }
  else if (bSshUp && bFileVault && bCanRemote)
  {
    eState = AF_CARD_UNLOCK;
    pcRsn = "";
    pcDet = "Mac 在等待解锁，或 Afar 没在运行";
  }
  else if (bSshUp && bFileVault)
  {
    eState = AF_CARD_ATTENTION;
    pcRsn = "not_ready";
    pcDet = "Mac 在等待解锁，但还没记下远程解锁信息，这次请在 Mac 上解锁";
  }
  else if (bSshUp)
  {
    eState = AF_CARD_ATTENTION;
    pcRsn = "agent_down";
    pcDet = "Mac 开着，但 Afar 没响应（停在登录窗口，或 Afar 已退出）";
  }

  if (NULL != peState)
  {
    *peState = eState;
  }
  af__copy_str(pcReason, uReasonCap, pcRsn);
  af__copy_str(pcDetail, uDetailCap, pcDet);
  if (NULL != pbClearAwait)
  {
    *pbClearAwait = bClear;
  }
  return;
}

const char *af_ipad_card_state_str(in af_ipad_card_state_et eState)
{
  switch (eState)
  {
  case AF_CARD_ONLINE:
    return "online";
  case AF_CARD_CONNECTING:
    return "connecting";
  case AF_CARD_SHOWING:
    return "showing";
  case AF_CARD_UNLOCK:
    return "unlock";
  case AF_CARD_ATTENTION:
    return "attention";
  case AF_CARD_OFFLINE:
  default:
    return "offline";
  }
}

const char *af_ipad_unlock_stage_str(in af_unlock_stage_et eStage)
{
  switch (eStage)
  {
  case AF_UNLOCK_UNLOCKED:
    return "unlocked";
  case AF_UNLOCK_DROPPED:
    return "dropped";
  case AF_UNLOCK_STARTED:
    return "started";
  case AF_UNLOCK_NEEDS_LOGIN:
    return "needs_login";
  case AF_UNLOCK_NO_AGENT:
    return "no_agent";
  default:
    return "dropped";
  }
}

const char *af_ipad_unlock_stage_msg(in af_unlock_stage_et eStage)
{
  switch (eStage)
  {
  case AF_UNLOCK_UNLOCKED:
    return "磁盘已解锁，Mac 正在继续开机";
  case AF_UNLOCK_DROPPED:
    return "密码已发出，Mac 随即断开了连接（开机解锁时通常如此），正在确认 Mac 是否继续开机";
  case AF_UNLOCK_STARTED:
    return "Mac 已开机并已登录，已重新启动 Afar";
  case AF_UNLOCK_NEEDS_LOGIN:
    return "Mac 已开机，停在登录窗口：请在 Mac 上登录一次，Afar 会自动连上";
  case AF_UNLOCK_NO_AGENT:
    return "Mac 已开机并已登录，但没有安装 Afar 的开机自启：请在 Mac 上运行 afar-agent install";
  default:
    return "未知状态";
  }
}

const char *af_ipad_unlock_err_code(in af_unlock_err_et eErr)
{
  switch (eErr)
  {
  case AF_UNLOCK_OK:
    return "";
  case AF_UNLOCK_ERR_UNREACHABLE:
    return "offline";
  case AF_UNLOCK_ERR_HOST_KEY:
    return "host_key_changed";
  case AF_UNLOCK_ERR_WRONG_PW:
    return "wrong_password";
  case AF_UNLOCK_ERR_OTHER:
  default:
    return "internal";
  }
}

bool af_ipad_normalize_screen(in uint32_t u32InW, in uint32_t u32InH,
                              out uint32_t *pu32Long, out uint32_t *pu32Short)
{
  uint32_t u32Long = (u32InW >= u32InH) ? u32InW : u32InH;
  uint32_t u32Short = (u32InW >= u32InH) ? u32InH : u32InW;

  if ((u32Long < AF_SCREEN_LONG_MIN) || (u32Long > AF_SCREEN_LONG_MAX))
  {
    return false;
  }
  if ((u32Short < AF_SCREEN_SHORT_MIN) || (u32Short > AF_SCREEN_SHORT_MAX))
  {
    return false;
  }
  /* 宽高比短边/长边 ∈ [0.6, 0.8]，用精确整数乘法避免浮点误差 */
  if (((uint64_t)u32Short * 5u < (uint64_t)u32Long * 3u) ||
      ((uint64_t)u32Short * 5u > (uint64_t)u32Long * 4u))
  {
    return false;
  }

  if (NULL != pu32Long)
  {
    *pu32Long = u32Long;
  }
  if (NULL != pu32Short)
  {
    *pu32Short = u32Short;
  }
  return true;
}

void af_ipad_sort_cards_desc(io af_ipad_card_sort_item_st *pastItems, in size_t uCount)
{
  size_t uI = 1u;

  if ((NULL == pastItems) || (uCount < 2u))
  {
    return;
  }
  /* 稳定插入排序：iPad 配对 Mac 数极小（通常 < 16），相等 last_used 保持原序 */
  for (uI = 1u; uI < uCount; uI++)
  {
    af_ipad_card_sort_item_st stKey = pastItems[uI];
    size_t uJ = uI;

    while ((uJ > 0u) && (pastItems[uJ - 1u].u64LastUsed < stKey.u64LastUsed))
    {
      pastItems[uJ] = pastItems[uJ - 1u];
      uJ--;
    }
    pastItems[uJ] = stKey;
  }
  return;
}

static bool af__addr_seen(in const char *const *ppcList, in size_t uCnt, in const char *pcAddr)
{
  size_t uI = 0u;

  for (uI = 0u; uI < uCnt; uI++)
  {
    if (0 == strcmp(ppcList[uI], pcAddr))
    {
      return true;
    }
  }
  return false;
}

size_t af_ipad_merge_addrs(in const char *pcPrimary,
                           in const char *const *ppcExisting, in size_t uExistCnt,
                           in size_t uMaxAddrs, out const char **ppcOut)
{
  size_t uOutCnt = 0u;
  size_t uI = 0u;

  if ((NULL == ppcOut) || (0u == uMaxAddrs))
  {
    return 0u;
  }
  if ((NULL != pcPrimary) && ('\0' != pcPrimary[0]))
  {
    ppcOut[uOutCnt] = pcPrimary;
    uOutCnt++;
  }
  if (NULL == ppcExisting)
  {
    return uOutCnt;
  }
  for (uI = 0u; (uI < uExistCnt) && (uOutCnt < uMaxAddrs); uI++)
  {
    const char *pcCur = ppcExisting[uI];

    if ((NULL == pcCur) || ('\0' == pcCur[0]))
    {
      continue;
    }
    if (!af__addr_seen(ppcOut, uOutCnt, pcCur))
    {
      ppcOut[uOutCnt] = pcCur;
      uOutCnt++;
    }
  }
  return uOutCnt;
}
