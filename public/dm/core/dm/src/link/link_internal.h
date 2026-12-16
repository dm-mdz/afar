/**
 ******************************************************************************
 * @file    link_internal.h
 * @brief   dm_link 模块内部私有契约（仅 link.c / proto 协议插件 / dm.c / mod.c 使用）。
 *
 * 1. 声明内置传输协议注册入口与收尾入口，保证 link.c 与 proto 协议插件零互相 #include；
 * 2. 收口路由事务、按归属代次的在途排空计数与停止接新连原语，避免污染公共 dm/link.h。
 ******************************************************************************
 */
#ifndef DM_LINK_INTERNAL_H
#define DM_LINK_INTERNAL_H

#include <dm/link.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- 内置协议注册与收尾（由 src/link/proto/ 各协议文件实现） ---- */
#ifdef DM_ENABLE_PROTO_TCP
int dm__link_tcp_register(void);
#endif
#ifdef DM_ENABLE_PROTO_UDP
int dm__link_udp_register(void);
void dm__link_udp_fini(void);
void dm__link_udp_idle_timeout_set(dm_in uint64 u64IdleMs);
#endif
#ifdef DM_ENABLE_PROTO_IPC
int dm__link_ipc_register(void);
void dm__link_ipc_fini(void);
#endif
#ifdef DM_ENABLE_TLS
int dm__link_tls_register(void);
void dm__link_tls_fini(void);
#endif

/* ---- 供协议插件上报错帧计数 ---- */

/* ---- 供 dm.c / mod.c 使用的路由事务与排空原语 ---- */
/* 开启路由切换事务：静态快照双 256 槽表，事务中仅允许写空槽或归属 u32OldOwner 的槽 */
int dm__link_route_tx_begin(dm_in uint32 u32OldOwner, dm_in uint32 u32NewOwner);
/* 提交路由事务：清理 u32OldOwner 遗留的孤儿路由槽 */
void dm__link_route_tx_commit(void);
/* 回滚路由事务：瞬时从静态快照恢复双路由表，0 业务中断 */
void dm__link_route_tx_rollback(void);

/* 查询指定归属代次当前在途数（pfBefore + pfWork->pfAfter + 该归属发出的在途出站请求） */
uint32 dm__link_owner_inflight_get(dm_in uint32 u32OwnerID);
/* 摘除指定归属代次的全部路由，并静默取消其挂起的出站请求（防卸载后悬垂回调） */
void dm__link_owner_unregister(dm_in uint32 u32OwnerID);
/* 查询全局当前在途任务总数（供 Graceful Drain 判断排空） */
uint32 dm__link_total_inflight_get(void);
/* 停止全部监听端点并拒绝后续入站新 REQ（立即回 DM_BUSY，供 Graceful Drain 使用） */
void dm__link_stop_accept(void);

#ifdef __cplusplus
}
#endif

#endif /* DM_LINK_INTERNAL_H */
