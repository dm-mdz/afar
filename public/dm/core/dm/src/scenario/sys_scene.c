/**
 ******************************************************************************
 * @file    sys_scene.c
 * @brief   dm 第 5 层内置系统场景（纯 TLV 协议处理：ECHO / STAT / MEM / LOG / SHUTDOWN / MOD）。
 *
 * 遵守与用户 src/scenario/ 完全相同的五层隔离规范：
 *   - 0 命令表、0 字符串分词、0 堆分配（16KB 栈上 TLV 编码并严检 DM_OVERFLOW）；
 *   - 严禁平级互调其他场景，仅通过公开 API 与 dm.c 注入的停机回调协作。
 ******************************************************************************
 */

#define DM_LOG_MOD "sys"
#include <dm.h>
#include <dm/link.h>
#include <dm/log.h>
#include <dm/mem.h>
#ifdef DM_ENABLE_MOD
#include <dm/mod.h>
#endif
#include <dm/sys_proto.h>
#include <dm/tlv.h>

#include <string.h> /* memset */

#define DM__SYS_RESP_BUF_SIZE 16384u
#define DM__SYS_DRAIN_DEFAULT_MS 5000u
#define DM__SYS_DRAIN_MAX_MS 600000u
#ifdef DM_ENABLE_MOD
#define DM__SYS_MOD_LIST_MAX 128u
#define DM__SYS_MOD_PATH_MAX 512u
#endif

typedef void (*dm__sys_shutdown_cb)(dm_in int iExitCode, dm_in uint32 u32DrainMs);

static dm__sys_shutdown_cb g_pfSysShutdown = NULL;

static int dm__sys_on_echo(dm_in void *pvArg)
{
  dm_link_msg_st *pstMsg = (dm_link_msg_st *)pvArg;
  uint8 au8Out[DM__SYS_RESP_BUF_SIZE];
  dm_tlv_wr_st stWr;
  dm_tlv_rd_st stRd;
  dm_tlv_item_st stItem;
  const uint8 *pu8Val = NULL;
  uint32 u32ValLen = 0u;
  int iRc = 0;

  if (pstMsg->u32Len > 0u)
  {
    dm_tlv_rd_init(&stRd, pstMsg->pu8Data, (size_t)pstMsg->u32Len);
    while (1 == (iRc = dm_tlv_next(&stRd, &stItem)))
    {
      if (DM_SYS_T_DATA == stItem.u16Tag)
      {
        pu8Val = stItem.pu8Val;
        u32ValLen = stItem.u32Len;
      }
    }
    if (0 != iRc)
    {
      return dm_link_response(pstMsg->u64ConnID, pstMsg->u32Seq, DM_LINK_ERR_ARG, NULL, 0u);
    }
  }

  dm_tlv_wr_init(&stWr, au8Out, sizeof(au8Out));
  (void)dm_tlv_put_bytes(&stWr, DM_SYS_T_DATA, pu8Val, u32ValLen);
  if (!dm_tlv_wr_ok(&stWr))
  {
    return dm_link_response(pstMsg->u64ConnID, pstMsg->u32Seq, DM_OVERFLOW, NULL, 0u);
  }
  return dm_link_response(pstMsg->u64ConnID, pstMsg->u32Seq, DM_SUCCESS, au8Out,
                          (uint32)dm_tlv_wr_len(&stWr));
}

static int dm__sys_on_stat(dm_in void *pvArg)
{
  dm_link_msg_st *pstMsg = (dm_link_msg_st *)pvArg;
  dm_link_stats_st stStats;
  uint8 au8Out[DM__SYS_RESP_BUF_SIZE];
  dm_tlv_wr_st stWr;

  memset(&stStats, 0, sizeof(stStats));
  dm_link_stats_get(&stStats);

  dm_tlv_wr_init(&stWr, au8Out, sizeof(au8Out));
  (void)dm_tlv_put_str(&stWr, DM_SYS_T_VER, dm_version_string());
  (void)dm_tlv_put_str(&stWr, DM_SYS_T_UV_VER, dm_uv_version_string());
  (void)dm_tlv_put_u64(&stWr, DM_SYS_T_CONNS_CUR, stStats.u64ConnsCur);
  (void)dm_tlv_put_u64(&stWr, DM_SYS_T_CONNS_TOTAL, stStats.u64ConnsTotal);
  (void)dm_tlv_put_u64(&stWr, DM_SYS_T_RX_FRAMES, stStats.u64RxFrames);
  (void)dm_tlv_put_u64(&stWr, DM_SYS_T_TX_FRAMES, stStats.u64TxFrames);
  (void)dm_tlv_put_u64(&stWr, DM_SYS_T_RX_BYTES, stStats.u64RxBytes);
  (void)dm_tlv_put_u64(&stWr, DM_SYS_T_TX_BYTES, stStats.u64TxBytes);
  (void)dm_tlv_put_u64(&stWr, DM_SYS_T_WIRE_ERRS, stStats.u64WireErrs);
  (void)dm_tlv_put_u64(&stWr, DM_SYS_T_PENDING_REQS, stStats.u64PendingReqs);
  (void)dm_tlv_put_u64(&stWr, DM_SYS_T_BACKPRESS, stStats.u64Backpress);

  if (!dm_tlv_wr_ok(&stWr))
  {
    return dm_link_response(pstMsg->u64ConnID, pstMsg->u32Seq, DM_OVERFLOW, NULL, 0u);
  }
  return dm_link_response(pstMsg->u64ConnID, pstMsg->u32Seq, DM_SUCCESS, au8Out,
                          (uint32)dm_tlv_wr_len(&stWr));
}

static int dm__sys_on_mem(dm_in void *pvArg)
{
  dm_link_msg_st *pstMsg = (dm_link_msg_st *)pvArg;
  uint8 au8Out[DM__SYS_RESP_BUF_SIZE];
  dm_tlv_wr_st stWr;
  int iTag = 0;

  dm_tlv_wr_init(&stWr, au8Out, sizeof(au8Out));
  (void)dm_tlv_put_u64(&stWr, DM_SYS_T_BAD_FREE, dm_mem_bad_free_count());

  for (iTag = 0; iTag < DM_MEM_TAG_COUNT; iTag++)
  {
    dm_mem_tag_stat_st stStat;
    const char *pcName = NULL;

    memset(&stStat, 0, sizeof(stStat));
    dm_mem_tag_stat(iTag, &stStat);
    if ((0u == stStat.u64LiveBlocks) && (0u == stStat.u64TotalAllocs))
    {
      continue;
    }
    pcName = dm_mem_tag_get_name(iTag);
    (void)dm_tlv_put_u16(&stWr, DM_SYS_T_TAG_ID, (uint16)iTag);
    (void)dm_tlv_put_str(&stWr, DM_SYS_T_TAG_NAME, (NULL != pcName) ? pcName : "unknown");
    (void)dm_tlv_put_u64(&stWr, DM_SYS_T_LIVE_BLK, stStat.u64LiveBlocks);
    (void)dm_tlv_put_u64(&stWr, DM_SYS_T_LIVE_BYTES, stStat.u64LiveBytes);
    (void)dm_tlv_put_u64(&stWr, DM_SYS_T_TOTAL_ALLOC, stStat.u64TotalAllocs);
    if (!dm_tlv_wr_ok(&stWr))
    {
      return dm_link_response(pstMsg->u64ConnID, pstMsg->u32Seq, DM_OVERFLOW, NULL, 0u);
    }
  }
  return dm_link_response(pstMsg->u64ConnID, pstMsg->u32Seq, DM_SUCCESS, au8Out,
                          (uint32)dm_tlv_wr_len(&stWr));
}

static int dm__sys_on_log(dm_in void *pvArg)
{
  dm_link_msg_st *pstMsg = (dm_link_msg_st *)pvArg;
  uint8 au8Out[64];
  dm_tlv_wr_st stWr;
  dm_tlv_rd_st stRd;
  dm_tlv_item_st stItem;
  uint8 u8NewLvl = 0u;
  int iHasNewLvl = 0;
  int iRc = 0;

  /* P2-2: 完整校验整帧 TLV 后再执行状态变更，杜绝半截生效 */
  if (pstMsg->u32Len > 0u)
  {
    dm_tlv_rd_init(&stRd, pstMsg->pu8Data, (size_t)pstMsg->u32Len);
    while (1 == (iRc = dm_tlv_next(&stRd, &stItem)))
    {
      uint8 u8Lvl = 0u;
      if (DM_SYS_T_LOG_LEVEL != stItem.u16Tag)
      {
        continue;
      }
      if (!dm_tlv_as_u8(&stItem, &u8Lvl))
      {
        return dm_link_response(pstMsg->u64ConnID, pstMsg->u32Seq, DM_LINK_ERR_ARG, NULL, 0u);
      }
      if (u8Lvl > (uint8)DM_LOG_LEVEL_NONE)
      {
        return dm_link_response(pstMsg->u64ConnID, pstMsg->u32Seq, DM_RANGE, NULL, 0u);
      }
      u8NewLvl = u8Lvl;
      iHasNewLvl = 1;
    }
    if (0 != iRc)
    {
      return dm_link_response(pstMsg->u64ConnID, pstMsg->u32Seq, DM_LINK_ERR_ARG, NULL, 0u);
    }
    if (0 != iHasNewLvl)
    {
      dm_log_set_level((dm_log_level_et)u8NewLvl);
    }
  }

  dm_tlv_wr_init(&stWr, au8Out, sizeof(au8Out));
  (void)dm_tlv_put_u8(&stWr, DM_SYS_T_LOG_LEVEL, (uint8)dm_log_get_level());
  return dm_link_response(pstMsg->u64ConnID, pstMsg->u32Seq, DM_SUCCESS, au8Out,
                          (uint32)dm_tlv_wr_len(&stWr));
}

static int dm__sys_on_shutdown(dm_in void *pvArg)
{
  dm_link_msg_st *pstMsg = (dm_link_msg_st *)pvArg;
  int32 i32ExitCode = 0;
  uint32 u32DrainMs = DM__SYS_DRAIN_DEFAULT_MS;
  dm_tlv_rd_st stRd;
  dm_tlv_item_st stItem;
  int iRc = 0;

  if (pstMsg->u32Len > 0u)
  {
    dm_tlv_rd_init(&stRd, pstMsg->pu8Data, (size_t)pstMsg->u32Len);
    while (1 == (iRc = dm_tlv_next(&stRd, &stItem)))
    {
      if (DM_SYS_T_EXIT_CODE == stItem.u16Tag)
      {
        if (!dm_tlv_as_i32(&stItem, &i32ExitCode))
        {
          return dm_link_response(pstMsg->u64ConnID, pstMsg->u32Seq, DM_LINK_ERR_ARG, NULL, 0u);
        }
      }
      else if (DM_SYS_T_DRAIN_MS == stItem.u16Tag)
      {
        if (!dm_tlv_as_u32(&stItem, &u32DrainMs))
        {
          return dm_link_response(pstMsg->u64ConnID, pstMsg->u32Seq, DM_LINK_ERR_ARG, NULL, 0u);
        }
      }
    }
    if (0 != iRc)
    {
      return dm_link_response(pstMsg->u64ConnID, pstMsg->u32Seq, DM_LINK_ERR_ARG, NULL, 0u);
    }
  }
  if (((0 != i32ExitCode) && (DM_EXIT_RESTART != i32ExitCode)) ||
      (u32DrainMs > DM__SYS_DRAIN_MAX_MS))
  {
    return dm_link_response(pstMsg->u64ConnID, pstMsg->u32Seq, DM_RANGE, NULL, 0u);
  }

  /* 先回响应（dm_try_write 直进内核缓冲），再请求主循环优雅 Drain，防止客户端收到 EOF */
  (void)dm_link_response(pstMsg->u64ConnID, pstMsg->u32Seq, DM_SUCCESS, NULL, 0u);
  if (NULL != g_pfSysShutdown)
  {
    g_pfSysShutdown((int)i32ExitCode, u32DrainMs);
  }
  return DM_SUCCESS;
}

#ifdef DM_ENABLE_MOD
static int dm__sys_on_mod_list(dm_in dm_link_msg_st *pstMsg)
{
  dm_mod_info_st astMods[DM__SYS_MOD_LIST_MAX];
  uint8 au8Out[DM__SYS_RESP_BUF_SIZE];
  dm_tlv_wr_st stWr;
  int iCount = 0;
  int i = 0;

  iCount = dm_mod_list(astMods, DM__SYS_MOD_LIST_MAX);
  dm_tlv_wr_init(&stWr, au8Out, sizeof(au8Out));
  for (i = 0; i < iCount; i++)
  {
    (void)dm_tlv_put_str(&stWr, DM_SYS_T_MOD_ITEM_NAME, astMods[i].acName);
    (void)dm_tlv_put_str(&stWr, DM_SYS_T_MOD_ITEM_VER, astMods[i].acVer);
    (void)dm_tlv_put_u32(&stWr, DM_SYS_T_MOD_ITEM_OWNER, astMods[i].u32OwnerID);
    (void)dm_tlv_put_u32(&stWr, DM_SYS_T_MOD_ITEM_INFLIGHT, astMods[i].u32InFlight);
    (void)dm_tlv_put_u8(&stWr, DM_SYS_T_MOD_ITEM_STATE, astMods[i].u8State);
    if (!dm_tlv_wr_ok(&stWr))
    {
      return dm_link_response(pstMsg->u64ConnID, pstMsg->u32Seq, DM_OVERFLOW, NULL, 0u);
    }
  }
  return dm_link_response(pstMsg->u64ConnID, pstMsg->u32Seq, DM_SUCCESS, au8Out,
                          (uint32)dm_tlv_wr_len(&stWr));
}
#endif

static int dm__sys_on_mod(dm_in void *pvArg)
{
  dm_link_msg_st *pstMsg = (dm_link_msg_st *)pvArg;
#ifdef DM_ENABLE_MOD
  char acName[DM_MOD_NAME_MAX] = "";
  char acPath[DM__SYS_MOD_PATH_MAX] = "";
  dm_tlv_rd_st stRd;
  dm_tlv_item_st stItem;
  int iRc = DM_SUCCESS;

  if (DM_SYS_MOD_SUB_LIST == pstMsg->u16SubID)
  {
    return dm__sys_on_mod_list(pstMsg);
  }
  if (pstMsg->u32Len > 0u)
  {
    dm_tlv_rd_init(&stRd, pstMsg->pu8Data, (size_t)pstMsg->u32Len);
    while (1 == (iRc = dm_tlv_next(&stRd, &stItem)))
    {
      if (DM_SYS_T_MOD_NAME == stItem.u16Tag)
      {
        if (!dm_tlv_as_cstr(&stItem, acName, sizeof(acName)))
        {
          return dm_link_response(pstMsg->u64ConnID, pstMsg->u32Seq, DM_OVERFLOW, NULL, 0u);
        }
      }
      else if (DM_SYS_T_MOD_PATH == stItem.u16Tag)
      {
        if (!dm_tlv_as_cstr(&stItem, acPath, sizeof(acPath)))
        {
          return dm_link_response(pstMsg->u64ConnID, pstMsg->u32Seq, DM_OVERFLOW, NULL, 0u);
        }
      }
    }
    if (0 != iRc)
    {
      return dm_link_response(pstMsg->u64ConnID, pstMsg->u32Seq, DM_LINK_ERR_ARG, NULL, 0u);
    }
  }

  if (DM_SYS_MOD_SUB_LOAD == pstMsg->u16SubID)
  {
    iRc = ('\0' != acPath[0]) ? dm_mod_load(acPath) : DM_LINK_ERR_ARG;
  }
  else if (DM_SYS_MOD_SUB_RELOAD == pstMsg->u16SubID)
  {
    iRc = (('\0' != acName[0]) && ('\0' != acPath[0])) ? dm_mod_reload(acName, acPath)
                                                       : DM_LINK_ERR_ARG;
  }
  else if (DM_SYS_MOD_SUB_UNLOAD == pstMsg->u16SubID)
  {
    iRc = ('\0' != acName[0]) ? dm_mod_unload(acName) : DM_LINK_ERR_ARG;
  }
  else
  {
    iRc = DM_UNSUPPORTED;
  }
  return dm_link_response(pstMsg->u64ConnID, pstMsg->u32Seq, iRc, NULL, 0u);
#else
  return dm_link_response(pstMsg->u64ConnID, pstMsg->u32Seq, DM_UNSUPPORTED, NULL, 0u);
#endif
}

int dm__sys_scene_init(dm_in dm__sys_shutdown_cb pfOnShutdown)
{
  int iRc = DM_SUCCESS;

  g_pfSysShutdown = pfOnShutdown;
  iRc = dm_link_request_register(DM_SYS_OP_ECHO, dm__sys_on_echo, NULL, NULL);
  if (DM_SUCCESS == iRc)
  {
    iRc = dm_link_request_register(DM_SYS_OP_STAT, dm__sys_on_stat, NULL, NULL);
  }
  if (DM_SUCCESS == iRc)
  {
    iRc = dm_link_request_register(DM_SYS_OP_MEM, dm__sys_on_mem, NULL, NULL);
  }
  if (DM_SUCCESS == iRc)
  {
    iRc = dm_link_request_register(DM_SYS_OP_LOG, dm__sys_on_log, NULL, NULL);
  }
  if (DM_SUCCESS == iRc)
  {
    iRc = dm_link_request_register(DM_SYS_OP_SHUTDOWN, dm__sys_on_shutdown, NULL, NULL);
  }
  if (DM_SUCCESS == iRc)
  {
    iRc = dm_link_request_register(DM_SYS_OP_MOD, dm__sys_on_mod, NULL, NULL);
  }
  return iRc;
}
