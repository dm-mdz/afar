/**
 ******************************************************************************
 * @file    mod.c
 * @brief   dm 顶层动态模块装配器实现（拷贝隔离 + ABI 校验 + 原子路由切换/回滚 + 排空卸载）。
 *
 * 关键安全约束：
 *   1. 全程仅在主 loop 线程调用，0 锁；
 *   2. 拷贝到暂存目录后再 dm_dlopen，绕开 Windows 文件锁与 POSIX dlopen inode 缓存；
 *   3. 同一模块名同时仅允许存在 1 个 DRAINING 实例，防连发 reload 导致代码页堆积；
 *   4. 1 个堆托管共享排空定时器（DRAINING 链表空立即 stop，空闲 0 CPU 唤醒）；
 *   5. 停机时若某模块仍有 u32InFlight > 0，记录 WARN 并跳过 dm_dlclose 由 OS 安全回收。
 ******************************************************************************
 */

#define DM_LOG_MOD "mod"
#include <dm.h>
#include <dm/list.h>
#include <dm/log.h>
#include <dm/mem.h>
#include <dm/mod.h>

#include "link/link_internal.h"

#include <ctype.h>  /* isalnum */
#include <stdio.h>  /* snprintf */
#include <string.h> /* memcpy / strcmp / strlen / strrchr */

#define DM__MOD_MAX 64u
#define DM__MOD_PATH_MAX 512u
#define DM__MOD_DRAIN_POLL_MS 10u

typedef struct dm__mod_node
{
  dm_list_node_st stNode;
  dm_lib_st stLib;
  void (*pfFini)(void);
  uint32 u32OwnerID;
  uint8 u8State;
  uint8 au8Pad[3];
  char acName[DM_MOD_NAME_MAX];
  char acVer[DM_MOD_VER_MAX];
  char acStagePath[DM__MOD_PATH_MAX];
} dm__mod_node_st;

static dm_list_st g_stModActiveList;
static dm_list_st g_stModDrainList;
static dm_timer_st *g_pstModDrainTimer = NULL;
static uint32 g_u32ModOwnerSeq = 1u;
static uint32 g_u32ModCopySeq = 1u;
static uint32 g_u32ModActiveCount = 0u;
static int g_iModInited = 0;
static uint8 g_u8ModOwnStageDir = 0u;
static char g_acModStageDir[DM__MOD_PATH_MAX];

static int dm__mod_name_valid(dm_in const char *pcName)
{
  size_t uLen = 0u;
  size_t uI = 0u;

  if (NULL == pcName)
  {
    return 0;
  }
  uLen = strlen(pcName);
  if ((0u == uLen) || (uLen >= DM_MOD_NAME_MAX))
  {
    return 0;
  }
  for (uI = 0u; uI < uLen; uI++)
  {
    unsigned char ucCh = (unsigned char)pcName[uI];
    if ((!isalnum(ucCh)) && ('_' != ucCh) && ('-' != ucCh))
    {
      return 0;
    }
  }
  return 1;
}

static const char *dm__mod_ext_of(dm_in const char *pcPath)
{
  const char *pcSlash = NULL;
  const char *pcBack = NULL;
  const char *pcBase = pcPath;
  const char *pcDot = NULL;

  if (NULL == pcPath)
  {
    return ".so";
  }
  pcSlash = strrchr(pcPath, '/');
  pcBack = strrchr(pcPath, '\\');
  if ((NULL != pcSlash) && ((NULL == pcBack) || (pcSlash > pcBack)))
  {
    pcBase = pcSlash + 1;
  }
  else if (NULL != pcBack)
  {
    pcBase = pcBack + 1;
  }
  pcDot = strrchr(pcBase, '.');
  if ((NULL != pcDot) && (strlen(pcDot) <= 8u))
  {
    return pcDot;
  }
  return ".so";
}

static void dm__mod_unlink_quiet(dm_in const char *pcPath)
{
  dm_fs_st stReq;

  if ((NULL == pcPath) || ('\0' == pcPath[0]))
  {
    return;
  }
  memset(&stReq, 0, sizeof(stReq));
  (void)dm_fs_unlink(NULL, &stReq, pcPath, NULL);
  dm_fs_req_cleanup(&stReq);
  return;
}

static dm__mod_node_st *dm__mod_find(dm_in dm_list_st *pstList, dm_in const char *pcName)
{
  dm_list_node_st *pstNode = NULL;

  DM_LIST_FOREACH(pstList, pstNode)
  {
    dm__mod_node_st *pstMod = DM_LIST_ENTRY(pstNode, dm__mod_node_st, stNode);
    if (0 == strcmp(pstMod->acName, pcName))
    {
      return pstMod;
    }
  }
  return NULL;
}

static void dm__mod_timer_close_cb(dm_in dm_handle_st *pstHandle)
{
  dm_free_tag(pstHandle);
  return;
}

static void dm__mod_finalize_node(dm_io dm__mod_node_st *pstMod)
{
  if (NULL == pstMod)
  {
    return;
  }
  if (NULL != pstMod->pfFini)
  {
    pstMod->pfFini();
  }
  dm_dlclose(&pstMod->stLib);
  dm__mod_unlink_quiet(pstMod->acStagePath);
  DM_LOG_INFO("[mod] unloaded '%s' (ver=%s owner=%u)", pstMod->acName, pstMod->acVer,
              (unsigned)pstMod->u32OwnerID);
  dm_mem_tag_free(pstMod);
  return;
}

static void dm__mod_on_drain_timer(dm_in dm_timer_st *pstTimer)
{
  dm_list_node_st *pstNode = NULL;
  dm_list_node_st *pstNext = NULL;

  (void)pstTimer;
  DM_LIST_FOREACH_SAFE(&g_stModDrainList, pstNode, pstNext)
  {
    dm__mod_node_st *pstMod = DM_LIST_ENTRY(pstNode, dm__mod_node_st, stNode);
    if (0u == dm__link_owner_inflight_get(pstMod->u32OwnerID))
    {
      dm_list_del_node(&pstMod->stNode);
      dm__mod_finalize_node(pstMod);
    }
  }
  if (dm_list_is_empty(&g_stModDrainList) && (NULL != g_pstModDrainTimer))
  {
    (void)dm_timer_stop(g_pstModDrainTimer);
  }
  return;
}

static void dm__mod_drain_timer_arm(void)
{
  dm_loop_st *pstLoop = dm_default_loop();

  if (dm_list_is_empty(&g_stModDrainList))
  {
    if (NULL != g_pstModDrainTimer)
    {
      (void)dm_timer_stop(g_pstModDrainTimer);
    }
    return;
  }
  if (NULL == g_pstModDrainTimer)
  {
    g_pstModDrainTimer = (dm_timer_st *)dm_calloc_tag(1u, sizeof(dm_timer_st), DM_MEM_TAG_MOD);
    if (NULL == g_pstModDrainTimer)
    {
      return;
    }
    if (DM_SUCCESS != dm_timer_init(pstLoop, g_pstModDrainTimer))
    {
      dm_free_tag(g_pstModDrainTimer);
      g_pstModDrainTimer = NULL;
      return;
    }
  }
  if (!dm_is_active((dm_handle_st *)g_pstModDrainTimer))
  {
    (void)dm_timer_start(g_pstModDrainTimer, dm__mod_on_drain_timer, DM__MOD_DRAIN_POLL_MS,
                         DM__MOD_DRAIN_POLL_MS);
  }
  return;
}

static void dm__mod_retire_node(dm_io dm__mod_node_st *pstMod)
{
  uint32 u32InFlight = dm__link_owner_inflight_get(pstMod->u32OwnerID);

  if (0u == u32InFlight)
  {
    dm__mod_finalize_node(pstMod);
    return;
  }
  pstMod->u8State = DM_MOD_STATE_DRAINING;
  dm_list_add_tail(&g_stModDrainList, &pstMod->stNode);
  DM_LOG_INFO("[mod] draining '%s' (ver=%s owner=%u inflight=%u)", pstMod->acName, pstMod->acVer,
              (unsigned)pstMod->u32OwnerID, (unsigned)u32InFlight);
  dm__mod_drain_timer_arm();
  return;
}

static int dm__mod_open_stage(dm_in const char *pcTag, dm_in const char *pcSrcPath,
                              dm_out dm_lib_st *pstLibOut,
                              dm_out const dm_mod_desc_st **ppstDescOut, dm_out char *pcStageOut)
{
  dm_fs_st stReq;
  void *pvSym = NULL;
  dm_mod_desc_fn pfDesc = NULL;
  const dm_mod_desc_st *pstDesc = NULL;
  const char *pcExt = dm__mod_ext_of(pcSrcPath);
  int iNeed = 0;
  int iRc = DM_SUCCESS;

  if ((NULL == pcSrcPath) || ('\0' == pcSrcPath[0]))
  {
    return DM_INVALID;
  }
  iNeed = snprintf(pcStageOut, DM__MOD_PATH_MAX, "%s/%s_v%u%s", g_acModStageDir,
                   (NULL != pcTag) ? pcTag : "mod", (unsigned)g_u32ModCopySeq++, pcExt);
  if ((iNeed <= 0) || ((size_t)iNeed >= DM__MOD_PATH_MAX))
  {
    return DM_OVERFLOW;
  }

  memset(&stReq, 0, sizeof(stReq));
  /* P1-1: 使用 EXCL 标志拒绝覆盖已存在文件或符号链接 */
  iRc = dm_fs_copyfile(NULL, &stReq, pcSrcPath, pcStageOut, DM_FS_COPYFILE_EXCL, NULL);
  dm_fs_req_cleanup(&stReq);
  if (0 != iRc)
  {
    DM_LOG_WARN("[mod] copyfile '%s' -> '%s' failed (rc=%d)", pcSrcPath, pcStageOut, iRc);
    return DM_MOD_ERR_LOAD;
  }

  memset(pstLibOut, 0, sizeof(*pstLibOut));
  if (0 != dm_dlopen(pcStageOut, pstLibOut))
  {
    DM_LOG_WARN("[mod] dlopen '%s' failed: %s", pcStageOut, dm_dlerror(pstLibOut));
    dm__mod_unlink_quiet(pcStageOut);
    return DM_MOD_ERR_LOAD;
  }

  if ((0 != dm_dlsym(pstLibOut, "dm_mod_desc", &pvSym)) || (NULL == pvSym))
  {
    DM_LOG_WARN("[mod] symbol 'dm_mod_desc' missing in '%s'", pcSrcPath);
    dm_dlclose(pstLibOut);
    dm__mod_unlink_quiet(pcStageOut);
    return DM_MOD_ERR_ABI;
  }

  memcpy((void *)&pfDesc, (const void *)&pvSym, sizeof(pfDesc));
  pstDesc = pfDesc();
  if ((NULL == pstDesc) || (DM_MOD_ABI_VER != pstDesc->u32AbiVer) ||
      (!dm__mod_name_valid(pstDesc->pcName)) || (NULL == pstDesc->pfInit))
  {
    DM_LOG_WARN("[mod] ABI or descriptor invalid in '%s'", pcSrcPath);
    dm_dlclose(pstLibOut);
    dm__mod_unlink_quiet(pcStageOut);
    return DM_MOD_ERR_ABI;
  }

  *ppstDescOut = pstDesc;
  return DM_SUCCESS;
}

static dm__mod_node_st *dm__mod_alloc_node(dm_in const dm_lib_st *pstLib,
                                           dm_in const dm_mod_desc_st *pstDesc,
                                           dm_in uint32 u32OwnerID, dm_in const char *pcStagePath)
{
  dm__mod_node_st *pstMod =
      (dm__mod_node_st *)dm_mem_tag_calloc(1u, sizeof(dm__mod_node_st), DM_MEM_TAG_MOD);

  if (NULL == pstMod)
  {
    return NULL;
  }
  pstMod->stLib = *pstLib;
  pstMod->pfFini = pstDesc->pfFini;
  pstMod->u32OwnerID = u32OwnerID;
  pstMod->u8State = DM_MOD_STATE_ACTIVE;
  (void)snprintf(pstMod->acName, sizeof(pstMod->acName), "%s", pstDesc->pcName);
  (void)snprintf(pstMod->acVer, sizeof(pstMod->acVer), "%s",
                 (NULL != pstDesc->pcVer) ? pstDesc->pcVer : "0.0.0");
  (void)snprintf(pstMod->acStagePath, sizeof(pstMod->acStagePath), "%s", pcStagePath);
  return pstMod;
}

int dm_mod_init(dm_in const char *pcStageDir)
{
  dm_fs_st stReq;
  int iNeed = 0;

  if (0 != g_iModInited)
  {
    return DM_SUCCESS;
  }
  dm_list_init(&g_stModActiveList);
  dm_list_init(&g_stModDrainList);
  g_pstModDrainTimer = NULL;
  g_u32ModOwnerSeq = 1u;
  g_u32ModCopySeq = 1u;
  g_u32ModActiveCount = 0u;
  g_u8ModOwnStageDir = 0u;
  g_acModStageDir[0] = '\0';

  if ((NULL != pcStageDir) && ('\0' != pcStageDir[0]))
  {
    int iMkRc = 0;
    if (strlen(pcStageDir) >= (sizeof(g_acModStageDir) - 64u))
    {
      return DM_OVERFLOW;
    }
    (void)snprintf(g_acModStageDir, sizeof(g_acModStageDir), "%s", pcStageDir);
    memset(&stReq, 0, sizeof(stReq));
    iMkRc = dm_fs_mkdir(NULL, &stReq, g_acModStageDir, 0700, NULL);
    dm_fs_req_cleanup(&stReq);
    if ((0 != iMkRc) && (DM_EEXIST != iMkRc))
    {
      DM_LOG_ERROR("[mod] mkdir stage dir '%s' failed (rc=%d)", g_acModStageDir, iMkRc);
      return DM_IO;
    }
  }
  else
  {
    char acTmp[384];
    char acTpl[DM__MOD_PATH_MAX];
    size_t uTmpLen = sizeof(acTmp);
    int iTmpRc = 0;

    if (0 != dm_os_tmpdir(acTmp, &uTmpLen))
    {
      (void)snprintf(acTmp, sizeof(acTmp), "/tmp");
    }
    iNeed = snprintf(acTpl, sizeof(acTpl), "%s/dm_mod_XXXXXX", acTmp);
    if ((iNeed <= 0) || ((size_t)iNeed >= (sizeof(g_acModStageDir) - 64u)))
    {
      return DM_OVERFLOW;
    }
    /* P1-1: 使用 dm_fs_mkdtemp 生成不可预测的 0700 独占暂存目录，防 /tmp 符号链接劫持 */
    memset(&stReq, 0, sizeof(stReq));
    iTmpRc = dm_fs_mkdtemp(NULL, &stReq, acTpl, NULL);
    if ((0 != iTmpRc) || (NULL == stReq.path))
    {
      dm_fs_req_cleanup(&stReq);
      DM_LOG_ERROR("[mod] mkdtemp '%s' failed (rc=%d)", acTpl, iTmpRc);
      return DM_IO;
    }
    (void)snprintf(g_acModStageDir, sizeof(g_acModStageDir), "%s", stReq.path);
    dm_fs_req_cleanup(&stReq);
    g_u8ModOwnStageDir = 1u;
  }

  g_iModInited = 1;
  return DM_SUCCESS;
}

void dm_mod_fini(void)
{
  dm_list_node_st *pstNode = NULL;
  dm_list_node_st *pstNext = NULL;

  if (0 == g_iModInited)
  {
    return;
  }
  if (NULL != g_pstModDrainTimer)
  {
    dm_timer_st *pstT = g_pstModDrainTimer;
    g_pstModDrainTimer = NULL;
    (void)dm_timer_stop(pstT);
    if (!dm_is_closing((dm_handle_st *)pstT))
    {
      dm_close((dm_handle_st *)pstT, dm__mod_timer_close_cb);
    }
  }

  DM_LIST_FOREACH_SAFE(&g_stModActiveList, pstNode, pstNext)
  {
    dm__mod_node_st *pstMod = DM_LIST_ENTRY(pstNode, dm__mod_node_st, stNode);
    dm_list_del_node(&pstMod->stNode);
    if (g_u32ModActiveCount > 0u)
    {
      g_u32ModActiveCount--;
    }
    dm__link_owner_unregister(pstMod->u32OwnerID);
    dm_list_add_tail(&g_stModDrainList, &pstMod->stNode);
  }

  DM_LIST_FOREACH_SAFE(&g_stModDrainList, pstNode, pstNext)
  {
    dm__mod_node_st *pstMod = DM_LIST_ENTRY(pstNode, dm__mod_node_st, stNode);
    uint32 u32InFlight = dm__link_owner_inflight_get(pstMod->u32OwnerID);

    dm_list_del_node(&pstMod->stNode);
    if (0u == u32InFlight)
    {
      dm__mod_finalize_node(pstMod);
    }
    else
    {
      /* S2 #1 安全兜底：仍有后台线程在途，跳过 dlclose 防 SIGSEGV，由 OS 进程退出回收 */
      DM_LOG_WARN("[mod] skip dlclose for '%s' (owner=%u inflight=%u) during shutdown",
                  pstMod->acName, (unsigned)pstMod->u32OwnerID, (unsigned)u32InFlight);
      dm__mod_unlink_quiet(pstMod->acStagePath);
      dm_mem_tag_free(pstMod);
    }
  }

  if (0u != g_u8ModOwnStageDir)
  {
    dm_fs_st stReq;
    memset(&stReq, 0, sizeof(stReq));
    (void)dm_fs_rmdir(NULL, &stReq, g_acModStageDir, NULL);
    dm_fs_req_cleanup(&stReq);
    g_u8ModOwnStageDir = 0u;
  }
  g_iModInited = 0;
  return;
}

int dm_mod_load(dm_in const char *pcPath)
{
  dm_lib_st stLib;
  const dm_mod_desc_st *pstDesc = NULL;
  char acStagePath[DM__MOD_PATH_MAX];
  dm__mod_node_st *pstMod = NULL;
  uint32 u32NewOwner = 0u;
  int iRc = DM_SUCCESS;

  if (0 == g_iModInited)
  {
    return DM_LINK_ERR_STATE;
  }
  if (g_u32ModActiveCount >= DM__MOD_MAX)
  {
    return DM_MOD_ERR_BUSY;
  }

  iRc = dm__mod_open_stage("load", pcPath, &stLib, &pstDesc, acStagePath);
  if (DM_SUCCESS != iRc)
  {
    return iRc;
  }
  if (NULL != dm__mod_find(&g_stModActiveList, pstDesc->pcName))
  {
    dm_dlclose(&stLib);
    dm__mod_unlink_quiet(acStagePath);
    return DM_EXISTS;
  }
  if (NULL != dm__mod_find(&g_stModDrainList, pstDesc->pcName))
  {
    dm_dlclose(&stLib);
    dm__mod_unlink_quiet(acStagePath);
    return DM_MOD_ERR_BUSY;
  }

  u32NewOwner = g_u32ModOwnerSeq++;
  pstMod = dm__mod_alloc_node(&stLib, pstDesc, u32NewOwner, acStagePath);
  if (NULL == pstMod)
  {
    dm_dlclose(&stLib);
    dm__mod_unlink_quiet(acStagePath);
    return DM_ALLOC;
  }

  iRc = dm__link_route_tx_begin(0u, u32NewOwner);
  if (DM_SUCCESS != iRc)
  {
    dm_dlclose(&stLib);
    dm__mod_unlink_quiet(acStagePath);
    dm_mem_tag_free(pstMod);
    return iRc;
  }

  if (DM_SUCCESS != pstDesc->pfInit())
  {
    dm__link_route_tx_rollback();
    dm_dlclose(&stLib);
    dm__mod_unlink_quiet(acStagePath);
    dm_mem_tag_free(pstMod);
    DM_LOG_WARN("[mod] load '%s' pfInit failed, rolled back", pstDesc->pcName);
    return DM_MOD_ERR_INIT;
  }
  dm__link_route_tx_commit();

  dm_list_add_tail(&g_stModActiveList, &pstMod->stNode);
  g_u32ModActiveCount++;
  DM_LOG_INFO("[mod] loaded '%s' (ver=%s owner=%u)", pstMod->acName, pstMod->acVer,
              (unsigned)pstMod->u32OwnerID);
  return DM_SUCCESS;
}

int dm_mod_reload(dm_in const char *pcName, dm_in const char *pcNewPath)
{
  dm__mod_node_st *pstOld = NULL;
  dm__mod_node_st *pstNew = NULL;
  dm_lib_st stLib;
  const dm_mod_desc_st *pstDesc = NULL;
  char acStagePath[DM__MOD_PATH_MAX];
  uint32 u32NewOwner = 0u;
  int iRc = DM_SUCCESS;

  if (0 == g_iModInited)
  {
    return DM_LINK_ERR_STATE;
  }
  if ((!dm__mod_name_valid(pcName)) || (NULL == pcNewPath) || ('\0' == pcNewPath[0]))
  {
    return DM_INVALID;
  }
  pstOld = dm__mod_find(&g_stModActiveList, pcName);
  if (NULL == pstOld)
  {
    return DM_MOD_ERR_NOT_FOUND;
  }
  /* S2 #1：同一模块若已有旧版处于 DRAINING，拒绝叠加新热替换 */
  if (NULL != dm__mod_find(&g_stModDrainList, pcName))
  {
    return DM_BUSY;
  }

  iRc = dm__mod_open_stage(pcName, pcNewPath, &stLib, &pstDesc, acStagePath);
  if (DM_SUCCESS != iRc)
  {
    return iRc;
  }
  if (0 != strcmp(pstDesc->pcName, pcName))
  {
    DM_LOG_WARN("[mod] reload name mismatch: expect '%s', got '%s'", pcName, pstDesc->pcName);
    dm_dlclose(&stLib);
    dm__mod_unlink_quiet(acStagePath);
    return DM_MOD_ERR_ABI;
  }

  u32NewOwner = g_u32ModOwnerSeq++;
  pstNew = dm__mod_alloc_node(&stLib, pstDesc, u32NewOwner, acStagePath);
  if (NULL == pstNew)
  {
    dm_dlclose(&stLib);
    dm__mod_unlink_quiet(acStagePath);
    return DM_ALLOC;
  }

  iRc = dm__link_route_tx_begin(pstOld->u32OwnerID, u32NewOwner);
  if (DM_SUCCESS != iRc)
  {
    dm_dlclose(&stLib);
    dm__mod_unlink_quiet(acStagePath);
    dm_mem_tag_free(pstNew);
    return iRc;
  }

  if (DM_SUCCESS != pstDesc->pfInit())
  {
    dm__link_route_tx_rollback();
    dm_dlclose(&stLib);
    dm__mod_unlink_quiet(acStagePath);
    dm_mem_tag_free(pstNew);
    DM_LOG_WARN("[mod] reload '%s' pfInit failed, rolled back to ver=%s", pcName, pstOld->acVer);
    return DM_MOD_ERR_INIT;
  }
  dm__link_route_tx_commit();
  /* 静默取消旧版挂起的出站请求，防卸载后回包踩悬垂回调 */
  dm__link_owner_unregister(pstOld->u32OwnerID);

  dm_list_del_node(&pstOld->stNode);
  dm_list_add_tail(&g_stModActiveList, &pstNew->stNode);
  DM_LOG_INFO("[mod] reloaded '%s' (%s -> %s, owner %u -> %u)", pcName, pstOld->acVer,
              pstNew->acVer, (unsigned)pstOld->u32OwnerID, (unsigned)pstNew->u32OwnerID);
  dm__mod_retire_node(pstOld);
  return DM_SUCCESS;
}

int dm_mod_unload(dm_in const char *pcName)
{
  dm__mod_node_st *pstMod = NULL;

  if (0 == g_iModInited)
  {
    return DM_LINK_ERR_STATE;
  }
  if (!dm__mod_name_valid(pcName))
  {
    return DM_INVALID;
  }
  pstMod = dm__mod_find(&g_stModActiveList, pcName);
  if (NULL == pstMod)
  {
    return DM_MOD_ERR_NOT_FOUND;
  }
  dm_list_del_node(&pstMod->stNode);
  if (g_u32ModActiveCount > 0u)
  {
    g_u32ModActiveCount--;
  }
  dm__link_owner_unregister(pstMod->u32OwnerID);
  dm__mod_retire_node(pstMod);
  return DM_SUCCESS;
}

int dm_mod_list(dm_out dm_mod_info_st *pastOut, dm_in uint32 u32MaxCount)
{
  dm_list_node_st *pstNode = NULL;
  uint32 u32Count = 0u;

  if ((0 == g_iModInited) || (NULL == pastOut) || (0u == u32MaxCount))
  {
    return 0;
  }
  DM_LIST_FOREACH(&g_stModActiveList, pstNode)
  {
    dm__mod_node_st *pstMod = DM_LIST_ENTRY(pstNode, dm__mod_node_st, stNode);
    if (u32Count >= u32MaxCount)
    {
      break;
    }
    memset(&pastOut[u32Count], 0, sizeof(pastOut[u32Count]));
    (void)snprintf(pastOut[u32Count].acName, sizeof(pastOut[u32Count].acName), "%s",
                   pstMod->acName);
    (void)snprintf(pastOut[u32Count].acVer, sizeof(pastOut[u32Count].acVer), "%s", pstMod->acVer);
    pastOut[u32Count].u32OwnerID = pstMod->u32OwnerID;
    pastOut[u32Count].u32InFlight = dm__link_owner_inflight_get(pstMod->u32OwnerID);
    pastOut[u32Count].u8State = DM_MOD_STATE_ACTIVE;
    u32Count++;
  }
  DM_LIST_FOREACH(&g_stModDrainList, pstNode)
  {
    dm__mod_node_st *pstMod = DM_LIST_ENTRY(pstNode, dm__mod_node_st, stNode);
    if (u32Count >= u32MaxCount)
    {
      break;
    }
    memset(&pastOut[u32Count], 0, sizeof(pastOut[u32Count]));
    (void)snprintf(pastOut[u32Count].acName, sizeof(pastOut[u32Count].acName), "%s",
                   pstMod->acName);
    (void)snprintf(pastOut[u32Count].acVer, sizeof(pastOut[u32Count].acVer), "%s", pstMod->acVer);
    pastOut[u32Count].u32OwnerID = pstMod->u32OwnerID;
    pastOut[u32Count].u32InFlight = dm__link_owner_inflight_get(pstMod->u32OwnerID);
    pastOut[u32Count].u8State = DM_MOD_STATE_DRAINING;
    u32Count++;
  }
  return (int)u32Count;
}
