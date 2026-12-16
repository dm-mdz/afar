/**
 ******************************************************************************
 * @file    link.h
 * @brief   dm 第 4 层通信内核公共接口（100% 协议无关、扁平 proto_id、全双工三路分流与 1:N 推送）。
 *
 * 架构边界：
 *   - 本头文件严禁掺入具体协议配置私货（如 TLS 证书配置独立于 <dm/link_tls.h>）；
 *   - link 内核与传输协议物理拆离：内置 TCP(1) / UDP(2) / IPC(3) / TLS(5) 位于 src/link/proto/，
 *     未来新增协议（如 SHM(4) / HTTP(6) / WS(7)）只需调用 dm_link_proto_register 接入；
 *   - link 只做外部帧路由，不对外暴露场景间分发接口；场景层严禁平级互调；
 *   - 线程约束：全部公开 API 仅在 dm_default_loop() 主循环线程调用（除 pfWork 运行在线程池）。
 ******************************************************************************
 */
#ifndef DM_LINK_H
#define DM_LINK_H

#include <stddef.h>
#include <dm.h>
#include <dm/type.h>
#include <dm/frame.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- 内置扁平传输协议 ID（1 种底层机制 = 1 个独立插件文件，位于 src/link/proto/） ---- */
#define DM_LINK_PROTO_TCP 1u  /* 内置：IPv4/IPv6 流式 TCP */
#define DM_LINK_PROTO_UDP 2u  /* 内置：IPv4/IPv6 数据报 UDP（一包一帧 + 空闲老化） */
#define DM_LINK_PROTO_IPC 3u  /* 内置：跨平台流式本地 IPC（UDS 0600 / Win Named Pipe） */
#define DM_LINK_PROTO_SHM 4u  /* 预留：未来共享内存零拷贝环插件 */
#define DM_LINK_PROTO_TLS 5u  /* 内置：跨网 TLS 1.2/1.3 加密流（配置头见 dm/link_tls.h） */
#define DM_LINK_PROTO_HTTP 6u /* 预留：未来 HTTP 网关插件 */
#define DM_LINK_PROTO_WS 7u   /* 预留：未来 WebSocket 网关插件 */

/* ---- 帧与默认参数常量 ---- */
#define DM_LINK_FRAME_HEAD DM_FRAME_HEAD       /* 基本帧头 16 字节 */
#define DM_LINK_FRAME_MAX DM_FRAME_MAX_DEFAULT /* 默认单帧最大载荷 1MB */
#define DM_LINK_REQ_TIMEOUT_DEFAULT_MS 5000u   /* 出站请求默认超时毫秒 */
#define DM_LINK_CONN_SUB_MAX 16u               /* 单条连接内嵌最大订阅主题数（0 堆分配） */

/* 不透明 64-bit 代次连接句柄：高 32 位非零代次 + 低 32 位槽号，断连后 O(1) 失效（0 UAF） */
typedef uint64 dm_conn_id_t;
#define DM_CONN_ID_INVALID 0u

/* 连接生命周期事件枚举 */
typedef enum dm_link_conn_ev
{
  DM_LINK_EV_OPEN = 1,      /* 连接建立成功（被动 accept 或主动 dial 成功） */
  DM_LINK_EV_OPEN_FAIL = 2, /* 主动 dial 建连失败（u64ConnID 为 DM_CONN_ID_INVALID） */
  DM_LINK_EV_CLOSE = 3      /* 连接已关闭并回收槽位 */
} dm_link_conn_ev_et;

/* 全局连接生命周期事件回调（动态热替换模块禁止覆盖全局回调） */
typedef void (*dm_link_conn_cb)(dm_in dm_link_conn_ev_et eEv, dm_in dm_conn_id_t u64ConnID,
                                dm_in int iErr, dm_io void *pvUser);

/* 出站请求回包视图（仅在 pfOnResp 回调期间有效，零拷贝） */
typedef struct dm_link_resp
{
  int32 i32Status;        /* 状态码：DM_SUCCESS 或负数错误码（含 DM_TIMEOUT / DM_LINK_ERR_STATE） */
  uint32 u32ReqID;        /* 对应的出站请求流水号 */
  dm_conn_id_t u64ConnID; /* 响应来源连接代次句柄 */
  const uint8 *pu8Data;   /* 响应 TLV 载荷只读指针（无载荷时为 NULL） */
  uint32 u32Len;          /* 响应载荷字节数 */
} dm_link_resp_st;

/* 出站请求结果回调（主循环线程触发；超时/断连也会回调且仅触发一次） */
typedef void (*dm_link_resp_cb)(dm_in const dm_link_resp_st *pstResp, dm_io void *pvUser);

/* 发起出站异步请求的参数结构体 */
typedef struct dm_link_req_opt
{
  dm_conn_id_t u64ConnID;   /* 目标活跃连接代次句柄 */
  uint16 u16OpID;           /* 目标业务操作号 */
  uint16 u16SubOp;          /* 二级子操作号（无子操作填 0） */
  uint32 u32TimeoutMs;      /* 超时毫秒数（0 表示使用默认 5000ms） */
  const void *pvData;       /* 请求 TLV 载荷指针（u32Len==0 时可 NULL） */
  uint32 u32Len;            /* 请求载荷字节数 */
  dm_link_resp_cb pfOnResp; /* 必填：响应/超时/断连回调 */
  void *pvUser;             /* 透传给 pfOnResp 的业务上下文指针 */
  uint32 *pu32ReqIDOut;     /* 可选输出：成功时写入分配的流水号，供 dm_link_request_cancel 使用 */
} dm_link_req_opt_st;

/* 入站 REQ / NOTIFY 交给 pfBefore 的上下文（栈上组装，pu8Data 零拷贝且返回即失效） */
typedef struct dm_link_msg
{
  uint16 u16ID;             /* REQ=u16OpID / NOTIFY=u16TopicID */
  uint16 u16SubID;          /* REQ=u16SubOp / NOTIFY=u16SubID */
  uint8 u8Type;             /* DM_FRAME_T_REQ(1) 或 DM_FRAME_T_NOTIFY(3) */
  uint8 u8Flag;             /* 帧头标志位 */
  uint32 u32Seq;            /* REQ=u32ReqID / NOTIFY=u32Seq */
  dm_conn_id_t u64ConnID;   /* 来源连接代次句柄 */
  const uint8 *pu8Data;     /* TLV 载荷只读指针（仅在 pfBefore 内有效；留给线程池须自行拷贝） */
  uint32 u32Len;            /* 载荷字节数 */
  uint32 u32OwnerID;        /* 所属路由归属代次（内核自动填写，用于全周期在途排空计数） */
  dm_link_work_cb pfWork;   /* 本路由注册的线程池 work 回调（NULL 表示纯主线程轻活） */
  dm_link_after_cb pfAfter; /* 本路由注册的主线程收尾回调（NULL 表示无收尾回调） */
} dm_link_msg_st;

/* 通信层运行期只读统计快照 */
typedef struct dm_link_stats
{
  uint64 u64ConnsCur;    /* 当前活跃连接数 */
  uint64 u64ConnsTotal;  /* 累计成功建立的连接总数 */
  uint64 u64RxFrames;    /* 累计接收的合法完整帧数 */
  uint64 u64TxFrames;    /* 累计发送成功的帧数 */
  uint64 u64RxBytes;     /* 累计接收载荷字节数 */
  uint64 u64TxBytes;     /* 累计发送载荷字节数 */
  uint64 u64WireErrs;    /* 累计线协议非法帧或握手错误数 */
  uint64 u64PendingReqs; /* 当前在途未回包的出站请求数 */
  uint64 u64Backpress;   /* 累计背压（DM_BUSY）丢弃/拒绝次数 */
} dm_link_stats_st;

/* 上行入站消息视图（协议插件栈上填充，pfOnMsg 返回前有效，零拷贝） */
typedef struct dm_link_in_msg
{
  uint8 u8Type;         /* DM_FRAME_T_REQ(1) / RESP(2) / NOTIFY(3) */
  uint8 u8Flag;         /* 帧标志位 */
  uint16 u16ID;         /* REQ=u16OpID / NOTIFY=u16TopicID / RESP=0 */
  uint16 u16SubID;      /* REQ=u16SubOp / NOTIFY=u16SubID / RESP=0 */
  int32 i32Status;      /* 仅 RESP 有效 */
  uint32 u32Seq;        /* REQ/RESP=u32ReqID / NOTIFY=u32Seq */
  const uint8 *pu8Body; /* 指向读缓冲内的载荷切片（零拷贝） */
  uint32 u32BodyLen;    /* TLV 载荷字节数 */
} dm_link_in_msg_st;

/* 下行出站消息视图（link.c 栈上填充，交给连接所属协议的 pfSend 编码发送） */
typedef struct dm_link_out_msg
{
  uint8 u8Type;         /* DM_FRAME_T_REQ / RESP / NOTIFY */
  uint8 u8Flag;         /* 帧标志位 */
  uint16 u16ID;         /* REQ=u16OpID / NOTIFY=u16TopicID / RESP=0 */
  uint16 u16SubID;      /* REQ=u16SubOp / NOTIFY=u16SubID / RESP=0 */
  int32 i32Status;      /* 仅 RESP 有效 */
  uint32 u32Seq;        /* REQ/RESP=u32ReqID / NOTIFY=u32Seq */
  const uint8 *pu8Body; /* 调用方只读载荷指针 */
  uint32 u32BodyLen;    /* TLV 载荷字节数 */
} dm_link_out_msg_st;

/* 协议插件 → link.c 上行回调表（link.c 在 listen/dial 时传入静态表） */
typedef struct dm_link_proto_up
{
  /* 建连成功：登记连接并返回 64-bit 代次句柄（槽满返回 DM_CONN_ID_INVALID） */
  dm_conn_id_t (*pfOnOpen)(dm_in uint16 u16ProtoID, dm_io void *pvProtoConn,
                           dm_in void *pvDialUser);
  /* 主动外呼建连失败回调 */
  void (*pfOnOpenFail)(dm_in uint16 u16ProtoID, dm_in int iErr, dm_in void *pvDialUser);
  /* 上送一条已切好的完整消息进入三路分流 */
  int (*pfOnMsg)(dm_in dm_conn_id_t u64ConnID, dm_in const dm_link_in_msg_st *pstIn);
  /* 底层连接关闭完成，通知内核归还连接槽位并触发 EV_CLOSE */
  void (*pfOnClose)(dm_in dm_conn_id_t u64ConnID, dm_in int iReason);
} dm_link_proto_up_st;

/* 传输协议插件描述符（5 钩子，向 dm_link 屏蔽底层字节流/数据报/加密差异） */
typedef struct dm_link_proto
{
  uint16 u16ProtoID;  /* 协议唯一编号（DM_LINK_PROTO_* 或用户自定义号段） */
  const char *pcName; /* 协议短名（如 "tcp"/"udp"/"ipc"/"tls"，仅用于日志） */
  /* 启动服务端监听端点，成功将不透明端点句柄写入 *ppvEp */
  int (*pfListen)(dm_io dm_loop_st *pstLoop, dm_in const char *pcAddr, dm_in uint16 u16Port,
                  dm_in const dm_link_proto_up_st *pstUp, dm_out void **ppvEp);
  /* 发起客户端外呼连接，结果经 pstUp->pfOnOpen / pfOnOpenFail 回报 */
  int (*pfDial)(dm_io dm_loop_st *pstLoop, dm_in const char *pcAddr, dm_in uint16 u16Port,
                dm_in const dm_link_proto_up_st *pstUp, dm_in void *pvUser);
  /* 将统一出站消息视图编码并发送到指定协议连接（支持 REQ/RESP/NOTIFY） */
  int (*pfSend)(dm_io void *pvProtoConn, dm_in const dm_link_out_msg_st *pstOut);
  /* 主动关闭单条协议连接（底层关闭完成后回调 pstUp->pfOnClose 归还槽位） */
  void (*pfCloseConn)(dm_io void *pvProtoConn);
  /* 停止并释放一个监听端点 */
  void (*pfStopEp)(dm_io void *pvEp);
} dm_link_proto_st;

/* ==================== 生命周期、协议管理与连接控制 ==================== */

/* 初始化通信层（幂等）：清空内部表并注册内置 TCP/UDP/IPC/TLS 协议（不自动绑端口） */
int dm_link_init(void);

/* 反初始化通信层：停止全部监听端点、关闭全部活跃连接、失败在途请求并关共享 timer */
void dm_link_fini(void);

/* 向 8 槽协议表注册传输协议插件（表满返回 DM_LINK_ERR_PROTO_FULL，重复返回 DM_EXISTS） */
int dm_link_proto_register(dm_in const dm_link_proto_st *pstProto);

/* 按协议 ID 查找已注册的协议描述符（未注册返回 NULL） */
const dm_link_proto_st *dm_link_proto_find(dm_in uint16 u16ProtoID);

/* 按指定协议启动监听（TCP/UDP/TLS 传 IP+端口；IPC 传管道/套接字路径且 u16Port 填 0） */
int dm_link_listen(dm_in uint16 u16ProtoID, dm_in const char *pcAddr, dm_in uint16 u16Port);

/* 按指定协议主动发起外呼建连（结果由 dm_link_conn_cb_set 通知；pvUser 透传绑定到新连接） */
int dm_link_dial(dm_in uint16 u16ProtoID, dm_in const char *pcAddr, dm_in uint16 u16Port,
                 dm_in void *pvUser);

/* 主动断开指定连接（传入 64-bit 代次句柄；已关闭或代次失效安全返回 DM_LINK_ERR_STATE） */
int dm_link_close(dm_in dm_conn_id_t u64ConnID);

/* 注册全局连接生命周期回调（收到 EV_OPEN / EV_OPEN_FAIL / EV_CLOSE 事件） */
void dm_link_conn_cb_set(dm_in dm_link_conn_cb pfOnConn, dm_in void *pvUser);

/* 为某条活跃连接绑定或更新业务私有上下文指针（断连后自动失效） */
int dm_link_conn_user_set(dm_in dm_conn_id_t u64ConnID, dm_in void *pvUser);

/* 获取某条活跃连接绑定的业务私有上下文指针（连接无效返回 NULL） */
void *dm_link_conn_user_get(dm_in dm_conn_id_t u64ConnID);

/* ==================== 入站消息路由注册与线程池提交 ==================== */

/* 注册入站请求（REQ）处理器：按 u16OpID 路由；轻活仅填 pfBefore，重活配 pfWork/pfAfter */
int dm_link_request_register(dm_in uint uiOpID, dm_in dm_link_before_cb pfBefore,
                             dm_in dm_link_work_cb pfWork, dm_in dm_link_after_cb pfAfter);

/* 注册入站通知（NOTIFY）处理器：按 u16TopicID 路由，与请求处理器同构三段签名 */
int dm_link_notify_register(dm_in uint uiTopicID, dm_in dm_link_before_cb pfBefore,
                            dm_in dm_link_work_cb pfWork, dm_in dm_link_after_cb pfAfter);

/* 查询指定 u16OpID 是否已注册入站请求处理器（1=已注册，0=未注册） */
int dm_link_request_is_registered(dm_in uint uiOpID);

/* 在 pfBefore 内将耗时任务投递到 libuv 线程池执行 pfWork，完成后自动回主线程调 pfAfter */
int dm_link_work_submit(dm_in dm_link_msg_st *pstMsg, dm_in void *pvArg);

/* ==================== 全双工收发：出站请求、回响应、单推与 1:N 广播 ==================== */

/* 作为客户端向对端发送一条异步请求（REQ），结果（含超时/断连）经 pstOpt->pfOnResp 回调 */
int dm_link_request(dm_in const dm_link_req_opt_st *pstOpt);

/* 主动取消一条尚未回包的在途出站请求（立即摘槽释放配额，迟到回包将静默丢弃） */
int dm_link_request_cancel(dm_in uint32 u32ReqID);

/* 回复对端发来的一条入站请求（RESP），携带状态码 iStatus 与 TLV 载荷 */
int dm_link_response(dm_in dm_conn_id_t u64ConnID, dm_in uint32 u32ReqID, dm_in int iStatus,
                     dm_in const void *pvData, dm_in uint32 u32Len);

/* 向单条指定连接发送一条单向通知（NOTIFY），无需对端回包 */
int dm_link_notify(dm_in dm_conn_id_t u64ConnID, dm_in uint16 u16TopicID, dm_in const void *pvData,
                   dm_in uint32 u32Len);

/* 将某条活跃连接加入指定主题 u16TopicID 的订阅集合（单连接最多 16 主题，0 堆分配） */
int dm_link_sub(dm_in dm_conn_id_t u64ConnID, dm_in uint16 u16TopicID);

/* 将某条活跃连接移出指定主题 u16TopicID 的订阅集合（连接断开时也会自动清空） */
int dm_link_unsub(dm_in dm_conn_id_t u64ConnID, dm_in uint16 u16TopicID);

/* 向所有订阅了 u16TopicID 的活跃连接 1:N 广播通知（自动递增 u32Seq，单连背压跳过不拖垮全局） */
int dm_link_publish(dm_in uint16 u16TopicID, dm_in const void *pvData, dm_in uint32 u32Len);

/* 读取通信层运行期只读统计快照（调用方提供输出结构体） */
void dm_link_stats_get(dm_out dm_link_stats_st *pstOut);

/* 供外部注册的传输协议插件上报错帧/握手非法计数（仅主循环线程调用） */
void dm_link_wire_err_inc(void);

#ifdef __cplusplus
}
#endif

#endif /* DM_LINK_H */
