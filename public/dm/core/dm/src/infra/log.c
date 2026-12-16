/**
 ******************************************************************************
 * @file    log.c
 * @author  MDZ
 * @version 0.0.0.1
 * @brief   dm 轻量分级日志与按大小轮转写入实现。
 ******************************************************************************
 */

#ifdef __cplusplus
extern "C"
{
#endif

#include <dm.h>
#include <dm/log.h>

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <time.h>
#include <errno.h>

/* ============================ 内部状态 ============================ */
#define DM_LOG_DIR_MAX 512
#define DM_LOG_PATH_MAX 1200
#define DM_LOG_BODY_MAX 2048
#define DM_LOG_LINE_MAX 2048
#define DM_LOG_BUF_SIZE ((size_t)64u * 1024u) /* 文件流缓冲(关掉逐行 flush 时才起作用) */

static FILE *g_fp = NULL;
static char g_acDir[DM_LOG_DIR_MAX] = {0};
static char g_acBase[128] = {0};
static char g_acPath[DM_LOG_PATH_MAX] = {0};
static _Atomic int g_eLevel = (int)DM_LOG_LEVEL_INFO;
static int g_iConsole = 1;
static int g_iFlush = 1;
static uint64 g_u64MaxSize = 0; /* 字节,0 = 不轮转 */
static int g_iMaxFiles = 0;
static uint64 g_u64CurSize = 0;
static int g_iInited = 0;
static uint32 g_u32TidEpoch = 1u;
static int g_iLogNextTid = 1;
static _Thread_local int g_iLogTid = -1;
static _Thread_local uint32 g_u32MyEpoch = 0u;

/* 时间戳按秒缓存:同一秒内复用,避开每次 localtime 的时区查表与全局锁 */
static time_t g_tLastSec = (time_t)0;
static char g_acTs[32] = {0};

/* ============================ 跨线程锁 ============================
 * 走适配层的 dm_mutex_*(内部即 libuv 的跨平台互斥量),
 * 不用 #ifdef _WIN32 / pthread,保持 dm 核心纯标准 C。
 * 锁随进程存活,不销毁 —— 免去"close 之后再 init"的悬垂竞态。 */
static dm_mutex_t g_stLock;
static dm_once_t g_stLockOnce = DM_ONCE_INIT;

static void dm__log_lock_init(void)
{
  dm_mutex_init(&g_stLock);
  return;
}

/* 多个线程可能同时写第一条日志:用 dm_once 保证锁只初始化一次 */
static void dm__log_lock(void)
{
  dm_once(&g_stLockOnce, dm__log_lock_init);
  dm_mutex_lock(&g_stLock);
  return;
}

static void dm__log_unlock(void)
{
  dm_mutex_unlock(&g_stLock);
  return;
}

/* ============================ 辅助函数 ============================ */

static char dm__log_level_char(dm_in dm_log_level_et eLevel)
{
  switch (eLevel)
  {
  case DM_LOG_LEVEL_DEBUG:
    return 'D';
  case DM_LOG_LEVEL_INFO:
    return 'I';
  case DM_LOG_LEVEL_WARN:
    return 'W';
  case DM_LOG_LEVEL_ERROR:
    return 'E';
  default:
    return '?';
  }
}

/* 取当前毫秒时间戳字符串。调用点必须已持锁(内部用非线程安全的 localtime)。 */
static void dm__log_timestamp(dm_out char *pcOut, dm_in size_t uCap)
{
  dm_timeval64_st stTv = {0, 0};
  time_t tSec = (time_t)0;
  int iMs = 0;

  if (0 == dm_gettimeofday(&stTv))
  {
    tSec = (time_t)stTv.tv_sec;
    iMs = (int)(stTv.tv_usec / 1000);
    if ((iMs < 0) || (iMs > 999))
    {
      iMs = 0;
    }
  }
  else
  {
    tSec = time(NULL);
  }
  if (tSec != g_tLastSec)
  {
    struct tm *pstTm = localtime(&tSec);
    if (NULL != pstTm)
    {
      strftime(g_acTs, sizeof(g_acTs), "%Y-%m-%d %H:%M:%S", pstTm);
      g_tLastSec = tSec;
    }
  }
  snprintf(pcOut, uCap, "%s.%03d", g_acTs, iMs);
  return;
}

/* 同步建一级目录。dm_fs_mkdir 的 req 不能为 NULL(libuv 会直接回 UV_EINVAL),
 * 必须给一个真实请求体,并按 libuv 的约定 cleanup 掉它内部的路径分配。 */
static void dm__log_mkdir_one(dm_in const char *pcPath)
{
  dm_fs_st stReq;
  memset(&stReq, 0, sizeof(stReq));
  dm_fs_mkdir(NULL, &stReq, pcPath, 0755, NULL); /* 已存在则失败,忽略 */
  dm_fs_req_cleanup(&stReq);
  return;
}

/* 递归创建目录,支持 "a"、"a/b"、"a/b/c"。已存在则忽略。 */
static void dm__log_make_dirs(dm_in const char *pcPath)
{
  char acTmp[DM_LOG_DIR_MAX];
  size_t uLen = 0;
  size_t uIdx = 0;

  if ((NULL == pcPath) || ('\0' == *pcPath))
  {
    return;
  }

  uLen = strlen(pcPath);
  if (uLen >= sizeof(acTmp))
  {
    return;
  }
  memcpy(acTmp, pcPath, uLen + 1);

  /* 去掉结尾的分隔符 */
  while ((uLen > 1) && (('/' == acTmp[uLen - 1]) || ('\\' == acTmp[uLen - 1])))
  {
    acTmp[--uLen] = '\0';
  }

  for (uIdx = 1; uIdx < uLen; uIdx++)
  {
    if (('/' == acTmp[uIdx]) || ('\\' == acTmp[uIdx]))
    {
      char cSaved = acTmp[uIdx];
      acTmp[uIdx] = '\0';
      dm__log_mkdir_one(acTmp);
      acTmp[uIdx] = cSaved;
    }
  }
  dm__log_mkdir_one(acTmp);
  return;
}

/* 打开当前日志文件(追加模式),并记录其大小 */
static int dm__log_open_current(void)
{
  if ('\0' == g_acPath[0])
  {
    return DM_SUCCESS;
  }

  g_fp = fopen(g_acPath, "ab");
  if (NULL == g_fp)
  {
    fprintf(stderr, "[dm] log open '%s' failed: %s\n", g_acPath, strerror(errno));
    return DM_IO;
  }

  /* 必须在任何流操作之前设置 */
  setvbuf(g_fp, NULL, _IOFBF, DM_LOG_BUF_SIZE);

  if (0 == fseek(g_fp, 0, SEEK_END))
  {
    long lPos = ftell(g_fp);
    g_u64CurSize = (lPos > 0) ? (uint64)lPos : 0u;
  }
  else
  {
    g_u64CurSize = 0u;
  }
  return DM_SUCCESS;
}

/* 轮转:base.log -> base.log.1 -> base.log.2 ... */
static void dm__log_rotate(void)
{
  char acFrom[DM_LOG_PATH_MAX + 16]; /* 路径 + ".<序号>" */
  char acTo[DM_LOG_PATH_MAX + 16];
  int iIdx = 0;

  if (NULL != g_fp)
  {
    fclose(g_fp);
    g_fp = NULL;
  }

  if (g_iMaxFiles > 0)
  {
    /* 删除最老的那个 */
    snprintf(acFrom, sizeof(acFrom), "%s.%d", g_acPath, g_iMaxFiles);
    remove(acFrom);

    /* 依次后移:.i -> .i+1 */
    for (iIdx = g_iMaxFiles - 1; iIdx >= 1; iIdx--)
    {
      snprintf(acFrom, sizeof(acFrom), "%s.%d", g_acPath, iIdx);
      snprintf(acTo, sizeof(acTo), "%s.%d", g_acPath, iIdx + 1);
      rename(acFrom, acTo); /* 不存在会失败,忽略 */
    }

    /* 当前文件 -> .1 */
    snprintf(acTo, sizeof(acTo), "%s.1", g_acPath);
    rename(g_acPath, acTo);
  }
  else
  {
    /* 不保留历史,直接清空 */
    remove(g_acPath);
  }

  g_u64CurSize = 0;
  dm__log_open_current();
  return;
}

/* ============================ 对外接口 ============================ */

int dm_log_init(dm_in const char *pcDir, dm_in const char *pcBaseName, dm_in dm_log_level_et eLevel,
                dm_in int iMaxSizeMb, dm_in int iMaxFiles)
{
  dm__log_lock();

  if (g_iInited)
  {
    dm__log_unlock();
    return DM_SUCCESS; /* 重复初始化直接返回成功 */
  }

  atomic_store_explicit(&g_eLevel, (int)eLevel, memory_order_relaxed);
  g_iConsole = 1;
  g_u32TidEpoch++;
  g_iLogNextTid = 1;
  g_iLogTid = 0;
  g_u32MyEpoch = g_u32TidEpoch;
  g_iMaxFiles = (iMaxFiles > 0) ? iMaxFiles : 0;
  g_u64MaxSize = (iMaxSizeMb > 0) ? ((uint64)iMaxSizeMb * 1024u * 1024u) : 0u;

  if ((NULL != pcBaseName) && ('\0' != *pcBaseName))
  {
    snprintf(g_acBase, sizeof(g_acBase), "%s", pcBaseName);
  }
  else
  {
    snprintf(g_acBase, sizeof(g_acBase), "%s", "app");
  }

  if ((NULL != pcDir) && ('\0' != *pcDir))
  {
    snprintf(g_acDir, sizeof(g_acDir), "%s", pcDir);
    dm__log_make_dirs(g_acDir);
    snprintf(g_acPath, sizeof(g_acPath), "%s/%s.log", g_acDir, g_acBase);
  }
  else
  {
    g_acDir[0] = '\0';
    g_acPath[0] = '\0';
  }

  if (('\0' != g_acPath[0]) && (DM_SUCCESS != dm__log_open_current()))
  {
    dm__log_unlock();
    return DM_IO;
  }

  g_iInited = 1;
  dm__log_unlock();
  return DM_SUCCESS;
}

void dm_log_close(void)
{
  dm__log_lock();
  if (!g_iInited)
  {
    dm__log_unlock();
    return;
  }
  if (NULL != g_fp)
  {
    fflush(g_fp);
    fclose(g_fp);
    g_fp = NULL;
  }
  g_iInited = 0;
  dm__log_unlock();
  return;
}

void dm_log_set_level(dm_in dm_log_level_et eLevel)
{
  atomic_store_explicit(&g_eLevel, (int)eLevel, memory_order_relaxed);
  return;
}

dm_log_level_et dm_log_get_level(void)
{
  return (dm_log_level_et)atomic_load_explicit(&g_eLevel, memory_order_relaxed);
}

void dm_log_set_console(dm_in int iEnable)
{
  dm__log_lock();
  g_iConsole = iEnable ? 1 : 0;
  dm__log_unlock();
  return;
}

void dm_log_set_flush(dm_in int iEnable)
{
  dm__log_lock();
  g_iFlush = iEnable ? 1 : 0;
  dm__log_unlock();
  return;
}

void dm_log_write(dm_in const dm_log_loc_st *pstLoc, dm_in const char *pcFmt, ...)
{
  char acBody[DM_LOG_BODY_MAX];
  char acLine[DM_LOG_LINE_MAX];
  char acTs[40];
  const char *pcShort = NULL;
  const char *pcMod = NULL;
  const char *pcSlash = NULL;
  const char *pcBack = NULL;
  va_list ap;
  int iCur = 0;
  int iBody = 0;
  int iLen = 0;

  if ((NULL == pstLoc) || (NULL == pcFmt) || (pstLoc->eLevel >= DM_LOG_LEVEL_NONE))
  {
    return;
  }
  iCur = atomic_load_explicit(&g_eLevel, memory_order_relaxed);
  if ((int)pstLoc->eLevel < iCur)
  {
    return;
  }

  /* 只保留文件名,去掉路径 */
  pcShort = (NULL != pstLoc->pcFile) ? pstLoc->pcFile : "?";
  if (NULL != pstLoc->pcFile)
  {
    pcSlash = strrchr(pstLoc->pcFile, '/');
    pcBack = strrchr(pstLoc->pcFile, '\\');
    if (pcBack > pcSlash)
    {
      pcSlash = pcBack;
    }
    if (NULL != pcSlash)
    {
      pcShort = pcSlash + 1;
    }
  }
  pcMod = ((NULL != pstLoc->pcMod) && ('\0' != pstLoc->pcMod[0])) ? pstLoc->pcMod : "dm";

  /*
   * 正文先在锁外格式化:vsnprintf 最费时,且只用栈上缓冲,不碰共享状态,
   * 多个 work 线程可以并发做这一步,锁只圈住时间戳 + 拼行 + 落盘。
   */
  va_start(ap, pcFmt);
  iBody = vsnprintf(acBody, sizeof(acBody), pcFmt, ap);
  va_end(ap);
  if (iBody < 0)
  {
    return;
  }

  dm__log_lock();
  if ((g_iLogTid < 0) || (g_u32MyEpoch != g_u32TidEpoch))
  {
    g_iLogTid = g_iLogNextTid++;
    g_u32MyEpoch = g_u32TidEpoch;
  }
  dm__log_timestamp(acTs, sizeof(acTs));
  iLen = snprintf(acLine, sizeof(acLine), "%s %c T%02d %-5s %s:%d  %s\n", acTs,
                  dm__log_level_char(pstLoc->eLevel), g_iLogTid, pcMod, pcShort, pstLoc->iLine,
                  acBody);
  if (iLen < 0)
  {
    dm__log_unlock();
    return;
  }
  /*
   * snprintf 返回的是"本该写多长",截断时会大于缓冲。
   * 夹到实际写入长度并补回末尾 '\n',保证每条日志独立成行且 g_u64CurSize 精确。
   */
  if ((size_t)iLen >= sizeof(acLine))
  {
    iLen = (int)sizeof(acLine) - 1;
    acLine[iLen - 1] = '\n';
  }

  /* 未初始化时:直出 stderr,不走文件与控制台开关 */
  if (!g_iInited)
  {
    size_t uWr = fwrite(acLine, 1u, (size_t)iLen, stderr);
    (void)uWr;
    fflush(stderr);
    dm__log_unlock();
    return;
  }

  /* 控制台统一写 stderr,避免污染业务 stdout 管道 */
  if (g_iConsole)
  {
    size_t uWr = fwrite(acLine, 1u, (size_t)iLen, stderr);
    (void)uWr;
    if (g_iFlush)
    {
      fflush(stderr);
    }
  }

  /* 文件 */
  if (NULL != g_fp)
  {
    if ((g_u64MaxSize > 0u) && (g_u64CurSize + (uint64)iLen >= g_u64MaxSize))
    {
      dm__log_rotate();
    }
    if (NULL != g_fp)
    {
      size_t uWr = fwrite(acLine, 1u, (size_t)iLen, g_fp);
      (void)uWr;
      g_u64CurSize += (uint64)iLen;
      if (g_iFlush)
      {
        fflush(g_fp);
      }
    }
  }

  dm__log_unlock();
  return;
}

#ifdef __cplusplus
}
#endif
