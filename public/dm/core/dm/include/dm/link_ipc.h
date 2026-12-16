/**
 ******************************************************************************
 * @file    link_ipc.h
 * @brief   dm 内置 IPC(3) 跨平台本地流协议安全配置头（0 污染 link.h，0 OS 头泄露）。
 *
 * 线程约束：dm_link_ipc_config_set() / dm_link_ipc_config_get() 仅在
 * dm_default_loop() 主线程、调用 dm_link_listen(DM_LINK_PROTO_IPC, ...) 之前调用。
 ******************************************************************************
 */
#ifndef DM_LINK_IPC_H
#define DM_LINK_IPC_H

#include <dm/type.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* IPC(3) 服务端访问控制级别（默认 DM_IPC_ACL_OWNER_ONLY，100% 向后兼容） */
typedef enum dm_ipc_acl
{
  DM_IPC_ACL_OWNER_ONLY = 0,  /* 默认：Unix 0600 / Windows 当前用户默认权限 */
  DM_IPC_ACL_APPCONTAINER = 1 /* Windows 原子建管授予 AppContainer + Edge LPAC 读写，
                               * 强制 PIPE_REJECT_REMOTE_CLIENTS 且拒绝 NETWORK/ANONYMOUS；
                               * Unix 端维持 0600 不放宽 */
} dm_ipc_acl_et;

/* IPC(3) 服务端安全配置参数（零初始化即为向后兼容默认策略） */
typedef struct dm_link_ipc_opts
{
  dm_ipc_acl_et eAcl;  /* 访问控制级别（默认 DM_IPC_ACL_OWNER_ONLY） */
  uint32 u32UnixMode;  /* Unix 权限位（0 表示默认 0600，仅接受 0600 / 0660） */
  uint8 bRejectRemote; /* Windows 强制 PIPE_REJECT_REMOTE_CLIENTS（默认 0=兼容既有 dm_pipe_bind；
                        * 设为 1 或 APPCONTAINER 模式时启用 Win32 原子建管并强制拒远端） */
  uint8 au8Pad[3];     /* 显式对齐填充，须清零（非零返回 DM_INVALID） */
} dm_link_ipc_opts_st;

/* 设置内置 IPC(3) 服务端安全配置（传入非 NULL 配置，非法字段返回 DM_INVALID） */
int dm_link_ipc_config_set(dm_in const dm_link_ipc_opts_st *pstOpts);

/* 查询当前生效的内置 IPC(3) 服务端安全配置快照（成功返回 DM_SUCCESS） */
int dm_link_ipc_config_get(dm_out dm_link_ipc_opts_st *pstOut);

#ifdef __cplusplus
}
#endif

#endif /* DM_LINK_IPC_H */
