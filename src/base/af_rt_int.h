/**
 * @file    af_rt_int.h
 * @brief   af_rt 内部子模块私有协作契约（仅 src/base/af_rt_*.c 包含）。
 */
#ifndef AF_RT_INT_H
#define AF_RT_INT_H

#include "base/af_rt.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AF_RT_DRAIN_HOLD_MAX 64u
#define AF_RT_DRAIN_DEFAULT_MS 5000u

/* 生命周期主控入口（供 af_rt_queue.c 在跨线程 quit 唤醒后触发 drain） */
void af_rt__on_quit_wakeup(void);

/* 队列、事件总线与 ID 定时器子模块 */
int af_rt__queue_init(dm_io dm_loop_st *pstLoop);
void af_rt__queue_wake(void);
int af_rt__queue_dispatch(dm_io af_rt_msg_st *pstMsg);
void af_rt__timers_stop(void);
void af_rt__queue_stop(void);
void af_rt__queue_fini(void);

/* 3 车道工作池子模块 */
int af_rt__pool_init(dm_io dm_loop_st *pstLoop);
void af_rt__pool_stop(void);
void af_rt__pool_fini(void);

/* 本机 CLI IPC 子模块 */
int af_rt__ipc_start(dm_in const af_rt_cfg_st *pstCfg);
void af_rt__ipc_stop(void);
void af_rt__ipc_fini(void);

#ifdef __cplusplus
}
#endif
#endif /* AF_RT_INT_H */
