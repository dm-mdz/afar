/**
 ******************************************************************************
 * @file    mod.h
 * @brief   dm 动态业务模块热加载 / 热替换 / 热卸载公开接口（仅主 loop 线程调用）。
 *
 * 动态业务库（.so / .dylib / .dll）必须与 dm_main 动态链接同一份共享库 libdm，
 * 并导出唯一符号：
 *   DM_MOD_EXPORT const dm_mod_desc_st *dm_mod_desc(void);
 *
 * 切换保证：
 *   1. 拷贝暂存副本再 dm_dlopen（绕开 Windows 文件锁与 POSIX inode 缓存）；
 *   2. ABI 版本强校验 + 原子路由事务（pfInit 失败瞬时回滚，旧版 0 影响）；
 *   3. 按归属代次等待在途任务归零后才调旧版 pfFini + dm_dlclose，长连接 0 中断。
 ******************************************************************************
 */
#ifndef DM_MOD_H
#define DM_MOD_H

#include <dm/type.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define DM_MOD_ABI_VER 1u /* 动态模块二进制契约版本号（加载时强校验，不匹配拒载） */

#ifndef DM_EXIT_RESTART
#define DM_EXIT_RESTART 75 /* 冷升级约定重启退出码（对应 EX_TEMPFAIL，供外部守护识别重启） */
#endif

#define DM_MOD_STATE_ACTIVE 1u   /* 运行中（当前接管对应 opID / topicID 新流量） */
#define DM_MOD_STATE_DRAINING 2u /* 排空中（已摘路由，等待旧在途任务归零后卸载） */

#define DM_MOD_NAME_MAX 32u /* 模块名称缓冲区上限（含结尾 NUL，最长 31 字节） */
#define DM_MOD_VER_MAX 32u  /* 模块版本缓冲区上限（含结尾 NUL，最长 31 字节） */

/* 动态业务库导出宏（仅用于修饰业务模块侧导出的 dm_mod_desc 函数） */
#ifndef DM_MOD_EXPORT
#if defined(_WIN32)
#define DM_MOD_EXPORT __declspec(dllexport)
#elif defined(__GNUC__) || defined(__clang__)
#define DM_MOD_EXPORT __attribute__((visibility("default")))
#else
#define DM_MOD_EXPORT
#endif
#endif

/* 动态业务库描述符（由业务库 dm_mod_desc() 返回指向静态常量的指针） */
typedef struct dm_mod_desc
{
  uint32 u32AbiVer;     /* 必须填 DM_MOD_ABI_VER */
  const char *pcName;   /* 模块唯一名称（1..31 字节，仅允许字母/数字/_/-） */
  const char *pcVer;    /* 语义版本字符串（如 "1.2.0"，NULL 时按 "0.0.0" 处理） */
  int (*pfInit)(void);  /* 模块初始化：注册本模块 opID/topicID，非 0 触发原子回滚 */
  void (*pfFini)(void); /* 模块清理：仅在 u32InFlight==0 后调用，释放模块内资源 */
} dm_mod_desc_st;

/* 业务动态库唯一导出符号签名 */
typedef const dm_mod_desc_st *(*dm_mod_desc_fn)(void);

/* 单个动态模块的运行期只读状态视图（供 mod-list 巡检展示） */
typedef struct dm_mod_info
{
  char acName[DM_MOD_NAME_MAX]; /* 模块名 */
  char acVer[DM_MOD_VER_MAX];   /* 版本号 */
  uint32 u32OwnerID;            /* 路由归属代次 ID */
  uint32 u32InFlight;           /* 当前在途任务数（归零后才允许卸载） */
  uint8 u8State;                /* DM_MOD_STATE_ACTIVE(1) / DM_MOD_STATE_DRAINING(2) */
  uint8 au8Pad[3];              /* 对齐保留字节 */
} dm_mod_info_st;

/* 初始化动态模块管理器（指定副本暂存目录，NULL 则使用系统临时目录下的独立子目录） */
int dm_mod_init(dm_in const char *pcStageDir);

/* 停机清理：停止共享排空定时器，卸载全部 u32InFlight==0 的模块（非零者跳过 dlclose 防崩） */
void dm_mod_fini(void);

/* 首次加载一个动态业务模块（拷副本 -> 验 ABI -> 原子路由事务 -> 激活） */
int dm_mod_load(dm_in const char *pcPath);

/* 热替换已加载的同名模块（不断长连接：新版接管新流量，旧版在途归零后自动安全卸载） */
int dm_mod_reload(dm_in const char *pcName, dm_in const char *pcNewPath);

/* 热卸载指定模块（先摘路由停新流量，在途归零后自动调 pfFini + dm_dlclose + 删副本） */
int dm_mod_unload(dm_in const char *pcName);

/* 查询当前所有 ACTIVE / DRAINING 模块信息快照（写入 pastOut，返回实际写入条数） */
int dm_mod_list(dm_out dm_mod_info_st *pastOut, dm_in uint32 u32MaxCount);

#ifdef __cplusplus
}
#endif

#endif /* DM_MOD_H */
