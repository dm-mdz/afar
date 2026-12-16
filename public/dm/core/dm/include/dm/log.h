/**
 ******************************************************************************
 * @file    log.h
 * @author  MDZ
 * @version 0.0.0.1
 * @brief   dm 轻量分级日志接口与轮转配置。
 ******************************************************************************
 */

#ifndef DM_LOG_H
#define DM_LOG_H

#include <dm/type.h>

#ifdef __cplusplus
extern "C"
{
#endif

#ifndef DM_PRINTF_FMT
#if defined(__GNUC__) || defined(__clang__)
#define DM_PRINTF_FMT(iFmt, iArgs) __attribute__((format(printf, iFmt, iArgs)))
#else
#define DM_PRINTF_FMT(iFmt, iArgs)
#endif
#endif

/* 日志级别,数值越小越详细 */
typedef enum dm_log_level
{
  DM_LOG_LEVEL_DEBUG = 0,
  DM_LOG_LEVEL_INFO,
  DM_LOG_LEVEL_WARN,
  DM_LOG_LEVEL_ERROR,
  DM_LOG_LEVEL_NONE /* 关闭全部日志 */
} dm_log_level_et;

/* 日志来源位置（打包传给 dm_log_write，避免超参并支持编译期格式校验） */
typedef struct dm_log_loc
{
  dm_log_level_et eLevel;
  const char *pcMod;
  const char *pcFile;
  int iLine;
} dm_log_loc_st;

/*
 * 初始化日志模块。
 *
 *   pcDir       : 日志目录,不存在会自动递归创建。传 NULL 表示只输出到控制台。
 *   pcBaseName  : 日志文件名前缀,如 "dm",实际文件为 dm.log。NULL 时使用 "app"。
 *   eLevel      : 全局最低日志级别,低于该级别的日志被丢弃。
 *   iMaxSizeMb  : 单个日志文件最大 MB,超过则轮转。<= 0 表示不轮转。
 *   iMaxFiles   : 轮转时保留的历史文件个数(不含当前文件)。<= 0 表示不保留。
 *
 * 返回 DM_SUCCESS 成功,否则为错误码。
 *
 * 注意:必须在其他线程使用日志之前调用一次。
 */
int dm_log_init(dm_in const char *pcDir, dm_in const char *pcBaseName, dm_in dm_log_level_et eLevel,
                dm_in int iMaxSizeMb, dm_in int iMaxFiles);

/* 关闭日志模块,刷新缓冲区并释放资源。程序退出前调用一次。 */
void dm_log_close(void);

/* 动态修改日志级别 */
void dm_log_set_level(dm_in dm_log_level_et eLevel);
dm_log_level_et dm_log_get_level(void);

/* 是否输出到控制台,默认开启 */
void dm_log_set_console(dm_in int iEnable);

/*
 * 是否每写一行就 fflush。
 * 默认开启(崩溃时日志不丢,便于定位);吞吐优先的场合可关掉,
 * 关掉后由 dm_log_close 与轮转负责刷盘。
 */
void dm_log_set_flush(dm_in int iEnable);

/*
 * 底层写入函数,一般不直接调用,用下面的宏更方便。
 * 会同时写入 stderr(若控制台开启)和文件(若已 init 且带 dir)。
 */
void dm_log_write(dm_in const dm_log_loc_st *pstLoc, dm_in const char *pcFmt, ...)
    DM_PRINTF_FMT(2, 3);

#ifndef DM_LOG_MOD
#define DM_LOG_MOD "dm"
#endif

#define DM_LOG__EMIT(eLvl, ...)                                                                    \
  do                                                                                               \
  {                                                                                                \
    const dm_log_loc_st stDmLogLoc_ = {(eLvl), DM_LOG_MOD, __FILE__, __LINE__};                    \
    dm_log_write(&stDmLogLoc_, __VA_ARGS__);                                                       \
  } while (0)

/* 便捷宏:自动带上模块名、文件名和行号,并启用编译期 printf 格式检查 */
#define DM_LOG_DEBUG(...) DM_LOG__EMIT(DM_LOG_LEVEL_DEBUG, __VA_ARGS__)
#define DM_LOG_INFO(...) DM_LOG__EMIT(DM_LOG_LEVEL_INFO, __VA_ARGS__)
#define DM_LOG_WARN(...) DM_LOG__EMIT(DM_LOG_LEVEL_WARN, __VA_ARGS__)
#define DM_LOG_ERROR(...) DM_LOG__EMIT(DM_LOG_LEVEL_ERROR, __VA_ARGS__)

#ifdef __cplusplus
}
#endif

#endif /* DM_LOG_H */
