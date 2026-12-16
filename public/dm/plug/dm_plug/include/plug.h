/**
 ******************************************************************************
 * @file    plug.h
 * @brief   dm 外部插件方案 A（轻量纯协议引擎）：纯 libc、16B 可扩展复用帧、全双工 O(1) 路由。
 *
 * 定位与分工：
 *   - 方案 A 仅链 libc，只包含 <dm/type.h> 与 <dm/frame.h>，不引入 libuv / mbedTLS / libdm；
 *   - 给自带网络栈或事件循环的宿主（Qt / Asio / Node / 嵌入式）嵌入使用；
 *   - 栈上拼 16B 基本头两段零拷贝交 pfSend；收包按 hlen*4 自动跳过扩展头，支持
 *     REQ / RESP（零子头直读 i32Status）/ NOTIFY 全双工三路分发；
 *   - 线程约束：所有 dm_plug_* 接口须在宿主同一事件线程内调用（无锁设计）。
 ******************************************************************************
 */
#ifndef DM_PLUG_H
#define DM_PLUG_H

#include <stddef.h>
#include <dm/type.h>
#include <dm/frame.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* ==========================================================================
 * 错误码（DM_PLUG_ERR_*，独立区间 [-120000, ...]）
 * ========================================================================== */
#define DM_PLUG_ERRNO_BASE (-120000)

#define DM_PLUG_OK 0

#define DM_PLUG_ERR_TIMEOUT (DM_PLUG_ERRNO_BASE)     /* 等待响应超时 */
#define DM_PLUG_ERR_NOT_CON (DM_PLUG_ERRNO_BASE - 1) /* 未连接或连接已断开 */
#define DM_PLUG_ERR_ARG (DM_PLUG_ERRNO_BASE - 2)     /* 参数非法或目标不存在 */
#define DM_PLUG_ERR_QUEUE (DM_PLUG_ERRNO_BASE - 3)   /* 在途请求表满或内存不足 */
#define DM_PLUG_ERR_WIRE (DM_PLUG_ERRNO_BASE - 4)    /* 线协议帧格式非法（魔数/版本/flag/超长） */
#define DM_PLUG_ERR_UNSUP (DM_PLUG_ERRNO_BASE - 5)   /* 对端未注册反向请求处理器 */
#define DM_PLUG_ERR_TLS (DM_PLUG_ERRNO_BASE - 6)     /* TLS 配置或握手失败 */
#define DM_PLUG_ERR_BUSY (DM_PLUG_ERRNO_BASE - 7)    /* 资源忙碌或重入限制 */

/* ---- 帧与容量常量 ---- */
#define DM_PLUG_FRAME_HEAD DM_FRAME_HEAD       /* 基本帧头 16 字节 */
#define DM_PLUG_FRAME_MAX DM_FRAME_MAX_DEFAULT /* 默认单帧最大载荷 1MB */
#define DM_PLUG_PENDING_MAX 64u                /* O(1) 代次在途请求表容量（须为 2 的幂） */

/* 不透明纯协议对话上下文句柄 */
typedef struct dm_plug dm_plug_t;

/* 收到 DM 反向发来的入站请求视图（零拷贝，仅在 pfOnReq 回调期间有效） */
typedef struct dm_plug_in_req
{
  uint16 u16OpID;       /* 业务操作号 */
  uint16 u16SubOp;      /* 二级子操作号 */
  uint8 u8Flag;         /* 帧头标志位 */
  uint32 u32ReqID;      /* 对端请求流水号（调用 dm_plug_response 时原样带回） */
  const uint8 *pu8Data; /* TLV 载荷只读指针（无载荷时为 NULL） */
  size_t uLen;          /* 载荷字节数 */
} dm_plug_in_req_st;

/* 收到 DM 主动发来的通知视图（零拷贝，仅在 pfOnNotify 回调期间有效） */
typedef struct dm_plug_notify
{
  uint16 u16TopicID;    /* 通知主题号 */
  uint16 u16SubID;      /* 二级子通道号 */
  uint32 u32Seq;        /* 推送序号（用于检测丢包或乱序） */
  const uint8 *pu8Data; /* TLV 载荷只读指针（无载荷时为 NULL） */
  size_t uLen;          /* 载荷字节数 */
} dm_plug_notify_st;

/* 出站请求响应回调（iStatus=0 成功，负数为 DM_* 或 DM_PLUG_ERR_*；pu8Body 仅回调期间有效） */
typedef void (*dm_plug_resp_cb)(dm_io void *pvUserdata, dm_in int iStatus,
                                dm_in const uint8 *pu8Body, dm_in size_t uBodyLen);

/* 收到 DM 反向入站请求回调（宿主可同步或异步调用 dm_plug_response 回包） */
typedef void (*dm_plug_req_cb)(dm_io void *pvUserdata, dm_in const dm_plug_in_req_st *pstReq);

/* 收到 DM 单向/1:N 推送通知回调 */
typedef void (*dm_plug_notify_cb)(dm_io void *pvUserdata, dm_in const dm_plug_notify_st *pstNote);

/* 宿主传输回调表（两段零拷贝直发 + 错帧/反向请求/通知上行钩子） */
typedef struct dm_plug_transport
{
  /* 必填：两段零拷贝发送（16B 基本头 + 载荷，uBodyLen 可为 0；返回 0 成功，非 0 失败） */
  int (*pfSend)(dm_in void *pvUserdata, dm_in const void *pvHead, dm_in size_t uHeadLen,
                dm_in const void *pvBody, dm_in size_t uBodyLen);
  /* 可选：收到非法魔数/版本/flag/超长帧时通知宿主断连 */
  void (*pfOnWireError)(dm_io void *pvUserdata, dm_in int iErr);
  /* 可选：收到 DM 反向 REQ 回调（为 NULL 时协议机自动快回 DM_PLUG_ERR_UNSUP） */
  dm_plug_req_cb pfOnReq;
  /* 可选：收到 DM 推送 NOTIFY 回调 */
  dm_plug_notify_cb pfOnNotify;
  /* 原样透传给上述全部回调的宿主上下文指针 */
  void *pvUserdata;
} dm_plug_transport_st;

/* 发起异步出站请求参数包 */
typedef struct dm_plug_req_opt
{
  uint16 u16OpID;           /* 目标业务操作号（必填，非 0） */
  uint16 u16SubOp;          /* 二级子操作号（无子操作填 0） */
  const void *pvBody;       /* TLV 请求载荷指针（uBodyLen==0 可 NULL） */
  size_t uBodyLen;          /* 请求载荷字节数 */
  uint32 u32TimeoutMs;      /* 可选超时毫秒提示（纯协议层不建 timer，供宿主参考） */
  dm_plug_resp_cb pfOnResp; /* 必填：响应或断连回调 */
  void *pvUserdata;         /* 透传给 pfOnResp 的业务上下文 */
  uint8 u8Flag;             /* 帧头标志位（默认 0；敏感载荷填 DM_FRAME_F_SENSITIVE） */
} dm_plug_req_opt_st;

/* ==================== 生命周期与字节喂入 ==================== */

/* 创建纯协议对话上下文（调用方负责调用 dm_plug_destroy 释放；失败返回 NULL） */
dm_plug_t *dm_plug_create(dm_in const dm_plug_transport_st *pstTransport);

/* 销毁上下文并释放内部分配的半包缓存（不触发在途回调；pstCtx==NULL 安全空操作） */
void dm_plug_destroy(dm_io dm_plug_t *pstCtx);

/* 宿主通知链路已建立就绪（清空残留半包并递增会话代次） */
int dm_plug_on_connected(dm_io dm_plug_t *pstCtx);

/* 宿主通知链路已断开（清空半包，并将所有在途请求就地回调 DM_PLUG_ERR_NOT_CON） */
void dm_plug_on_disconnected(dm_io dm_plug_t *pstCtx);

/* 查询当前是否处于已连接状态（1=已连接，0=未连接） */
int dm_plug_is_connected(dm_in const dm_plug_t *pstCtx);

/* 喂入底层收到的原始字节流：按 hlen*4 切帧并分发至 pfOnResp / pfOnReq / pfOnNotify */
size_t dm_plug_on_bytes(dm_io dm_plug_t *pstCtx, dm_in const void *pvData, dm_in size_t uLen);

/* ==================== 全双工收发：请求 / 取消 / 响应 / 通知 ==================== */

/* 向 DM 发起异步请求（REQ），占 64 槽代次表，可选将分配的流水号写入 *pu32ReqID */
int dm_plug_request(dm_io dm_plug_t *pstCtx, dm_in const dm_plug_req_opt_st *pstOpt,
                    dm_out uint32 *pu32ReqID);

/* 取消一条在途异步请求（O(1) 摘槽不触发回调，迟到响应静默丢弃） */
int dm_plug_request_cancel(dm_io dm_plug_t *pstCtx, dm_in uint32 u32ReqID);

/* 回复 DM 反向发来的入站请求（RESP，零子头直写帧头 i32Status + TLV 载荷） */
int dm_plug_response(dm_io dm_plug_t *pstCtx, dm_in uint32 u32ReqID, dm_in int iStatus,
                     dm_in const void *pvBody, dm_in size_t uBodyLen);

/* 向 DM 发送一条单向通知（NOTIFY，无需对端回包） */
int dm_plug_notify(dm_io dm_plug_t *pstCtx, dm_in uint16 u16TopicID, dm_in const void *pvData,
                   dm_in size_t uLen);

/* 将 DM_PLUG_ERR_* 错误码格式化为可读英文说明（返回写入字节数） */
int dm_plug_errno_str(dm_in int iErr, dm_out char *pcBuf, dm_in size_t uCap);

#ifdef __cplusplus
}
#endif

#endif /* DM_PLUG_H */
