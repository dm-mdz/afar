/**
 ******************************************************************************
 * @file    sys_proto.h
 * @brief   dm 零依赖内置系统场景契约头（6 个系统操作号与 TLV Tag，供 dm 与 cmddm 共用）。
 *
 * 只依赖 <dm/type.h>，不含 dm.h / link.h / uv.h，保持外部控制终端 cmddm 与 libdm 零耦合。
 ******************************************************************************
 */
#ifndef DM_SYS_PROTO_H
#define DM_SYS_PROTO_H

#include <dm/type.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* 冷升级约定重启退出码（对应 EX_TEMPFAIL，供外部守护进程识别重启升级） */
#ifndef DM_EXIT_RESTART
#define DM_EXIT_RESTART 75
#endif

/* ---- 内置系统场景保留操作号段 [0x00F0, 0x00FF] ---- */
#define DM_SYS_OP_ECHO 0x00F1u     /* 原样回显测试 */
#define DM_SYS_OP_STAT 0x00F2u     /* 查询运行版本与通信层统计快照 */
#define DM_SYS_OP_MEM 0x00F3u      /* 查询 SLUB 业务标签内存账本与 bad_frees */
#define DM_SYS_OP_LOG 0x00F4u      /* 查询或动态调整全局日志级别 */
#define DM_SYS_OP_SHUTDOWN 0x00F5u /* 优雅 Drain 停机或请求冷升级重启 */
#define DM_SYS_OP_MOD 0x00F6u      /* 动态业务模块热运维（u16SubOp 区分动作） */

/* ---- DM_SYS_OP_MOD 的 u16SubOp 动作编号 ---- */
#define DM_SYS_MOD_SUB_LIST 1u   /* 查询已加载/排空中动态模块列表 */
#define DM_SYS_MOD_SUB_LOAD 2u   /* 首次热加载动态业务模块 */
#define DM_SYS_MOD_SUB_RELOAD 3u /* 不断长连接热替换已有同名模块 */
#define DM_SYS_MOD_SUB_UNLOAD 4u /* 排空并热卸载指定模块 */

/* ---- DM_SYS_OP_ECHO TLV Tag ---- */
#define DM_SYS_T_DATA 1u /* 任意回显字节切片 */

/* ---- DM_SYS_OP_STAT TLV Tag ---- */
#define DM_SYS_T_VER 1u           /* DM 版本字符串 */
#define DM_SYS_T_UV_VER 2u        /* libuv 版本字符串 */
#define DM_SYS_T_CONNS_CUR 3u     /* 当前活跃连接数 (u64) */
#define DM_SYS_T_CONNS_TOTAL 4u   /* 累计连接总数 (u64) */
#define DM_SYS_T_RX_FRAMES 5u     /* 累计接收帧数 (u64) */
#define DM_SYS_T_TX_FRAMES 6u     /* 累计发送帧数 (u64) */
#define DM_SYS_T_RX_BYTES 7u      /* 累计接收载荷字节数 (u64) */
#define DM_SYS_T_TX_BYTES 8u      /* 累计发送载荷字节数 (u64) */
#define DM_SYS_T_WIRE_ERRS 9u     /* 累计线协议错误数 (u64) */
#define DM_SYS_T_PENDING_REQS 10u /* 当前在途出站请求数 (u64) */
#define DM_SYS_T_BACKPRESS 11u    /* 累计背压丢弃次数 (u64) */

/* ---- DM_SYS_OP_MEM TLV Tag ---- */
#define DM_SYS_T_BAD_FREE 1u     /* 累计非法/重复释放计数 (u64) */
#define DM_SYS_T_TAG_ID 16u      /* 重复组：标签编号 (u16) */
#define DM_SYS_T_TAG_NAME 17u    /* 重复组：标签名字符串 */
#define DM_SYS_T_LIVE_BLK 18u    /* 重复组：当前存活块数 (u64) */
#define DM_SYS_T_LIVE_BYTES 19u  /* 重复组：当前存活字节数 (u64) */
#define DM_SYS_T_TOTAL_ALLOC 20u /* 重复组：累计分配次数 (u64) */

/* ---- DM_SYS_OP_LOG TLV Tag ---- */
#define DM_SYS_T_LOG_LEVEL 1u /* 日志级别 (u8: 0=DEBUG..4=NONE) */

/* ---- DM_SYS_OP_SHUTDOWN TLV Tag ---- */
#define DM_SYS_T_EXIT_CODE 1u /* 期望退出码 (i32，默认 0；75=重启升级) */
#define DM_SYS_T_DRAIN_MS 2u  /* 最大排空超时毫秒 (u32，默认 5000ms) */

/* ---- DM_SYS_OP_MOD TLV Tag ---- */
#define DM_SYS_T_MOD_NAME 1u           /* 请求参数：目标模块名字符串 */
#define DM_SYS_T_MOD_PATH 2u           /* 请求参数：动态库路径字符串 */
#define DM_SYS_T_MOD_ITEM_NAME 16u     /* 列表重复组：模块名字符串 */
#define DM_SYS_T_MOD_ITEM_VER 17u      /* 列表重复组：版本号字符串 */
#define DM_SYS_T_MOD_ITEM_OWNER 18u    /* 列表重复组：路由归属代次 (u32) */
#define DM_SYS_T_MOD_ITEM_INFLIGHT 19u /* 列表重复组：当前在途计数 (u32) */
#define DM_SYS_T_MOD_ITEM_STATE 20u    /* 列表重复组：状态 (u8: 1=ACTIVE, 2=DRAINING) */

#ifdef __cplusplus
}
#endif

#endif /* DM_SYS_PROTO_H */
