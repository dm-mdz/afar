/**
 * @file    af_rt.h
 * @brief   Afar_C 超薄进程内运行期（基于 DM v3.5.0 adapter/link/flock/mem）。
 */
#ifndef AF_RT_H
#define AF_RT_H

#include <dm.h>
#include <dm/log.h>
#include <dm/mem.h>
#include <dm/type.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- 1. 派生宏、基础标签与错误码 ---- */
#define AF_MOD_LINKID(mod_id, sub_id) \
  ((uint16)(((uint16)(mod_id) << 8u) | ((uint16)(sub_id) & 0xFFu)))
#define AF_MOD_MEMTAG(mod_id, sub_idx) \
  ((int)(400u + (((uint)(mod_id) - 16u) * 4u) + ((uint)(sub_idx) & 0x03u)))
#define AF_MOD_ERR(mod_id, sub_err) \
  (-(200000 + (((int)(mod_id) - 16) * 1000) + (int)(sub_err)))

#define AF_TAG_RT     488
#define AF_TAG_JSON   489
#define AF_TAG_SECRET 490
#define AF_TAG_HTTP   491
#define AF_TAG_SOCK   492
#define AF_TAG_OS     493
#define AF_TAG_FS     494

#define AF_ERR_TOO_BIG       DM_OVERFLOW
#define AF_ERR_CANCELED      DM_ECANCELED
#define AF_ERR_AGAIN         DM_EAGAIN
#define AF_ERR_ADDR_IN_USE   DM_EADDRINUSE
#define AF_ERR_SHUTTING_DOWN (-190001)
#define AF_ERR_WRONG_THREAD  (-190002)
#define AF_ERR_CONN_GONE     (-190003)

#define AF_EV_READY          0x0001u
#define AF_RT_MOD_MAX        16u
#define AF_RT_EXT_MAX        4u
#define AF_RT_IPC_PATH_MAX   256u
#define AF_RT_TLV_TAG_JSON   0x0001u

#ifndef __cplusplus
_Static_assert(AF_MOD_MEMTAG(16u + AF_RT_MOD_MAX, 0u) <= AF_TAG_RT, "mod tag overlap");
_Static_assert(AF_TAG_FS < DM_MEM_TAG_COUNT, "rt tag overflow");
#endif

/* ---- 2. 固定本机 CLI IPC OpID 表（与 af_cli.c / 集成测试 1:1 对齐） ---- */
#define AF_IPC_OP_DIAG_SNAP  0x0001u /* "dm.diag.snapshot"  (status / diag) */
#define AF_IPC_OP_IFACE_LIST 0x0002u /* "dm.iface.list"     (接口自省列表) */
#define AF_IPC_OP_PAIR_CODE  0x0101u /* "auth.pair_code"    (pair / pair-code) */
#define AF_IPC_OP_SETUP_OPEN 0x0201u /* "setup.window_open" (setup / wake-existing) */
#define AF_IPC_OP_SES_DISC   0x0301u /* "session.disconnect"(disconnect) */
#define AF_IPC_OP_SES_DIAG   0x0302u /* "session.diag"      (diag session) */
#define AF_IPC_OP_SES_TRACE  0x0303u /* "session.trace"     (diag trace <mod> [sec]) */
#define AF_IPC_OP_VIEWER_WAKE   0x0401u /* "viewer.window_wake" */
#define AF_IPC_OP_VIEWER_STATUS 0x0402u /* "viewer.status" */
#define AF_IPC_OP_VIEWER_DIAG   0x0403u /* "viewer.diag" */
#define AF_IPC_OP_VIEWER_TRACE  0x0404u /* "viewer.trace" */
#define AF_IPC_OP_VIEWER_QUIT   0x0405u /* "viewer.quit" */

/* ---- 3. 生命周期、消息与扩展钩子结构体 ---- */
typedef struct af_rt_drain af_rt_drain_st;

typedef enum af_rt_src
{
  AF_RT_SRC_LOCAL = 0,
  AF_RT_SRC_TIMER = 1,
  AF_RT_SRC_EVENT = 2,
  AF_RT_SRC_IPC   = 3
} af_rt_src_et;

typedef struct af_rt_msg
{
  uint uiLinkID;
  uint8 *pu8Data;
  uint32 u32Len;
  uint8 u8Src;
  uint8 u8Rsv[3];
  uint64 u64Tag;
  uint64 u64ConnID; /* 仅 AF_RT_SRC_IPC 有效 */
  uint32 u32ReqID;  /* 仅 AF_RT_SRC_IPC 有效 */
} af_rt_msg_st;

typedef int (*af_rt_msg_cb)(dm_io af_rt_msg_st *pstMsg);
typedef void (*af_rt_work_cb)(dm_io void *pvArg);
typedef void (*af_rt_after_cb)(dm_io void *pvArg, dm_in int iStatus);

typedef struct af_rt_module
{
  uint16 u16ModID;
  const char *pcName;
  int (*pfInit)(void);
  int (*pfStart)(void); /* 可 NULL；所有模块 pfInit 成功后按序调用，再发布 AF_EV_READY */
  void (*pfDrain)(dm_io af_rt_drain_st *pstDrain); /* 可 NULL */
  void (*pfStop)(void); /* 可 NULL；drain 完成后、pfFini 前按倒序调用 */
  void (*pfFini)(void); /* 可 NULL；按倒序清理 */
} af_rt_module_st;

typedef struct af_rt_cfg
{
  const char *pcDataDir;    /* NULL = 不持单实例锁且不启本机 IPC */
  const char *pcLockName;   /* NULL = "agent.lock" */
  const char *pcLogDir;     /* NULL = 仅控制台 stderr */
  const char *pcLogName;    /* NULL = "agent" */
  uint8 u8LogLevel;         /* dm_log_level_et */
  bool_t bLogLevelSet;
  uint16 u16LogMaxMb;       /* 0 = 10 */
  uint16 u16LogKeep;        /* 0 = 5 */
  uint32 u32DrainMs;        /* 0 = 5000ms */
  bool_t bDisableIpc;       /* DM_TRUE = 跳过本机 IPC 监听（纯单测用） */
  const char *pcIpcName;    /* NULL 默认 "agent"，控端传 "viewer" */
} af_rt_cfg_st;

typedef struct af_rt_ext_hooks
{
  int (*pfBeforeInit)(dm_in const af_rt_cfg_st *pstCfg);
  void (*pfOnDrain)(void);
  void (*pfOnTeardown)(void);
  void (*pfOnEnd)(void);
} af_rt_ext_hooks_st;

/* ---- 4. 3 车道工作池契约 ---- */
typedef enum af_rt_lane
{
  AF_LANE_DEFAULT = 0,
  AF_LANE_DB      = 1,
  AF_LANE_HEAVY   = 2,
  AF_LANE_MAX     = 3
} af_rt_lane_et;

typedef struct af_rt_lane_cfg
{
  uint16 u16MinThreads;
  uint16 u16MaxThreads; /* AF_LANE_DB 须设 1u 保证严格 FIFO 串行 */
  uint32 u32IdleMs;     /* 预留字段（Wave 0 固定常驻 u16MaxThreads 条线程，0 扩缩抖动） */
  uint32 u32QueueCap;   /* 0 = 默认 4096，满返 DM_BUSY */
} af_rt_lane_cfg_st;

typedef struct af_rt_lane_stat
{
  uint16 u16LiveThreads;
  uint16 u16BusyThreads;
  uint32 u32Queued;
  uint64 u64DoneCount;
} af_rt_lane_stat_st;

/* ---- 5. 本机 CLI IPC 应答与客户端请求结构体 ---- */
typedef struct af_rt_ipc_reply
{
  uint64 u64ConnID;
  uint32 u32ReqID;
  bool_t bValid;
} af_rt_ipc_reply_st;

typedef struct af_rt_ipc_iface
{
  uint16 u16OpID;
  uint uiLinkID;
  const char *pcName;
  const char *pcDesc;
} af_rt_ipc_iface_st;

typedef struct af_rt_ipc_req
{
  const char *pcDataDir;
  const char *pcIface;     /* 按名查 OpID（支持 7 个标准接口名） */
  uint16 u16OpID;          /* 非 0 时直接使用，忽略 pcIface */
  const char *pcJsonBody;  /* NULL 默认 "{}" */
  uint32 u32TimeoutMs;     /* 0 默认 5000ms */
  const char *pcIpcName;   /* NULL 默认 "agent"，唤醒或诊断控端传 "viewer" */
} af_rt_ipc_req_st;

/* ---- 6. 主控生命周期 API ---- */
int af_rt_ext_register(dm_in const af_rt_ext_hooks_st *pstHooks);
void af_rt_ext_clear(void);
int af_rt_run(dm_in const af_rt_cfg_st *pstCfg, dm_in const af_rt_module_st *pastMods,
              dm_in uint uiModCount);
void af_rt_quit(dm_in int iExitCode);
int af_rt_last_err(void);
bool_t af_rt_is_quitting(void);
int af_rt_drain_hold(dm_io af_rt_drain_st *pstDrain);
void af_rt_drain_release(dm_in int iHold);
dm_loop_st *af_rt_loop(void);
int af_rt_mkdir_private(dm_in const char *pcDir);
int af_rt_write_atomic_private(dm_in const char *pcPath, dm_in const void *pvData,
                               dm_in size_t uLen);
void af_rt_debug_output(dm_in const char *pcMsg);
bool_t af_rt_any_host_is_local(dm_in const char *const *ppcHosts, dm_in uint32 u32Cnt);
bool_t af_rt_local_hostname(dm_out char *pcOut, dm_in size_t uCap);

/* ---- 7. MPSC 异步队列与事件总线 API ---- */
int af_rt_queue_reg(dm_in uint uiLinkID, dm_in af_rt_msg_cb pfCb);
bool_t af_rt_queue_has(dm_in uint uiLinkID);
int af_rt_post_async(dm_in uint uiLinkID, dm_in const void *pvData, dm_in uint32 u32Len);

int af_rt_ev_sub(dm_in uint uiEventID, dm_in af_rt_msg_cb pfCb);
int af_rt_ev_unsub(dm_in uint uiEventID, dm_in af_rt_msg_cb pfCb);
int af_rt_ev_pub(dm_in uint uiEventID, dm_in const void *pvData, dm_in uint32 u32Len);
int af_rt_ev_pub_sync(dm_in uint uiEventID, dm_in const void *pvData, dm_in uint32 u32Len);

/* ---- 8. ID 定时器 API ---- */
int af_rt_timer_add(dm_in uint32 u32DelayMs, dm_in uint32 u32RepeatMs, dm_in uint uiLinkID,
                    dm_in uint64 u64Tag, dm_out uint32 *pu32Timer);
int af_rt_timer_del(dm_in uint32 u32Timer);

/* ---- 9. 3 车道工作池 API ---- */
int af_rt_pool_set_lane(dm_in af_rt_lane_et eLane, dm_in const af_rt_lane_cfg_st *pstCfg);
int af_rt_pool_submit(dm_in af_rt_lane_et eLane, dm_in af_rt_work_cb pfWork,
                      dm_in af_rt_after_cb pfAfter, dm_io void *pvArg);
int af_rt_pool_stat(dm_in af_rt_lane_et eLane, dm_out af_rt_lane_stat_st *pstOut);

/* ---- 10. 本机 CLI IPC 服务端与客户端 API ---- */
int af_rt_ipc_path(dm_in const char *pcDataDir, dm_out char *pcOut, dm_in size_t uCap);
int af_rt_ipc_path_named(dm_in const char *pcDataDir, dm_in const char *pcIpcName,
                         dm_out char *pcOut, dm_in size_t uCap);
int af_rt_ipc_register(dm_in const af_rt_ipc_iface_st *pstIface);
int af_rt_ipc_reply_take(dm_in const af_rt_msg_st *pstMsg, dm_out af_rt_ipc_reply_st *pstReply);
int af_rt_ipc_reply_send(dm_in const af_rt_ipc_reply_st *pstReply, dm_in int iStatus,
                         dm_in const void *pvBody, dm_in uint32 u32Len);
int af_rt_ipc_call(dm_in const af_rt_ipc_req_st *pstReq, dm_out char *pcOut, dm_in size_t uOutCap);

#ifdef __cplusplus
}
#endif
#endif /* AF_RT_H */
