/**
 ******************************************************************************
 * @file    plug_client.h
 * @brief   dm 外部插件方案 B（完整连接客户端库 libdm_plug_full）：
 *          Opaque Pointer 0 <uv.h> / 0 mbedtls 头文件 / 0 libdm 泄露。
 *
 * 支持协议：TCP(1) / UDP(2) / IPC(3) / TLS(5)（TLS 1.2/1.3 与双向 mTLS）。
 * 支持双线程模式：
 *   - bBgThread = 0（默认，单线程 0 锁）：request / poll 内部驱动独立事件循环；
 *   - bBgThread = 1（后台 1 条 IO 线程）：支持多业务线程并发同步 dm_plug_client_request，
 *     共享单定时器管超时，穿插 NOTIFY 与反向 REQ 实时回调。
 *
 * 线程约束：
 *   - bBgThread = 1 时，pfOnNotify / pfOnReq / pfOnConn 均在后台 IO 线程触发；
 *   - 严禁在回调线程内调用 dm_plug_client_close()（防自 join 死锁）。
 ******************************************************************************
 */
#ifndef DM_PLUG_CLIENT_H
#define DM_PLUG_CLIENT_H

#include <stddef.h>
#include <dm/type.h>
#include <plug.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- 传输协议扁平编号（与 DM 核心 dm/link.h 一致） ---- */
#define DM_PLUG_PROTO_TCP 1u /* IPv4/IPv6 流式 TCP（u16Proto 填 0 默认 TCP） */
#define DM_PLUG_PROTO_UDP 2u /* IPv4/IPv6 数据报 UDP（单帧总长 <= 65507B） */
#define DM_PLUG_PROTO_IPC 3u /* 跨平台本地 IPC（UDS / Win Named Pipe，pcHost 传路径） */
#define DM_PLUG_PROTO_TLS 5u /* 跨网 TLS 1.2/1.3 加密流（配置见 dm_plug_tls_opt_st） */

#define DM_PLUG_DEFAULT_PORT 37373u      /* 默认连接端口 */
#define DM_PLUG_DEFAULT_CONNECT_MS 3000u /* 默认建连/TLS 握手超时毫秒 */
#define DM_PLUG_DEFAULT_TIMEOUT_MS 5000u /* 默认同步请求超时毫秒 */

/* 不透明跨平台客户端连接会话句柄 */
typedef struct dm_plug_client dm_plug_client_t;

/* 连接状态变化回调（bBgThread=1 时在后台 IO 线程触发） */
typedef void (*dm_plug_conn_cb)(dm_io void *pvUser, dm_in int bConnected, dm_in int iErr);

/* 同步请求入参结构体 */
typedef struct dm_plug_req
{
  uint16 u16OpID;      /* 目标业务操作号（必填，非 0） */
  uint16 u16SubOp;     /* 二级子操作号（无子操作填 0） */
  const void *pvReq;   /* 请求 TLV 载荷指针（uReqLen==0 时可 NULL） */
  size_t uReqLen;      /* 请求载荷字节数 */
  uint32 u32TimeoutMs; /* 本次请求超时毫秒（0 = 默认 5000ms） */
  uint8 u8Flag;        /* 帧头标志位（默认 0；敏感载荷填 DM_FRAME_F_SENSITIVE） */
} dm_plug_req_st;

/* 同步请求返回结果结构体（使用完毕须调 dm_plug_resp_free 释放 pu8Body） */
typedef struct dm_plug_resp
{
  int iStatus;    /* 状态码：0=成功，负数为 DM_* 或 DM_PLUG_ERR_* */
  uint8 *pu8Body; /* 响应 TLV 载荷堆副本（调用方用 dm_plug_resp_free 释放；无载荷时为 NULL） */
  size_t uLen;    /* 响应载荷字节数 */
} dm_plug_resp_st;

/* 客户端 TLS 证书与校验配置（仅 u16Proto == DM_PLUG_PROTO_TLS 时生效） */
typedef struct dm_plug_tls_opt
{
  const char *pcCaPem;      /* 可信 CA 证书 PEM 路径（校验服务端证书用，不校验可 NULL） */
  const char *pcCertPem;    /* 客户端证书 PEM 路径（双向 mTLS 时填写，单向可 NULL） */
  const char *pcKeyPem;     /* 客户端私钥 PEM 路径（与 pcCertPem 配对，释放自动擦零） */
  const char *pcServerName; /* 期望服务端 SNI 域名（可 NULL） */
  uint8 bVerifyPeer;        /* 1=强制校验服务端证书（生产默认）；0=仅开发自签测试 */
} dm_plug_tls_opt_st;

/* 客户端建连配置结构体 */
typedef struct dm_plug_client_opt
{
  uint16 u16Proto;                  /* 协议：0/1=TCP，2=UDP，3=IPC(pcHost 传路径)，5=TLS */
  const char *pcHost;               /* 主机 IP（默认 "127.0.0.1"）或 IPC 路径 */
  uint16 u16Port;                   /* 端口（TCP/UDP/TLS 0=默认 37373；IPC 填 0） */
  uint32 u32ConnectMs;              /* 建连/TLS 握手超时毫秒（0 = 默认 3000ms） */
  int bBgThread;                    /* 0=单线程按需泵（默认，0 锁）；1=后台独立 IO 线程 */
  const dm_plug_tls_opt_st *pstTls; /* TLS 配置指针（仅 u16Proto == 5 有效，其余填 NULL） */
  dm_plug_req_cb pfOnReq;           /* 可选：收到 DM 反向 REQ 回调（NULL 自动回 UNSUP） */
  dm_plug_notify_cb pfOnNotify;     /* 可选：收到 DM 推送 NOTIFY 回调 */
  dm_plug_conn_cb pfOnConn;         /* 可选：连接状态变化回调（bBgThread=1 时在 IO 线程触发） */
  void *pvUser;                     /* 原样透传给上述全部回调的业务上下文指针 */
} dm_plug_client_opt_st;

/* 建立到 DM 的连接会话（TCP/UDP/IPC/TLS）；失败返回 NULL 并可选向 *piErr 写错误码 */
dm_plug_client_t *dm_plug_client_open(dm_in const dm_plug_client_opt_st *pstOpt, dm_out int *piErr);

/* 同步发送一条请求并等待响应（bBgThread=1 支持多线程并发，穿插推送与反向请求不丢失） */
int dm_plug_client_request(dm_io dm_plug_client_t *pstCli, dm_in const dm_plug_req_st *pstReq,
                           dm_out dm_plug_resp_st *pstResp);

/* 回复 DM 反向发来的入站请求（pfOnReq 内零锁直发；其他业务线程自动经异步队列转发） */
int dm_plug_client_response(dm_io dm_plug_client_t *pstCli, dm_in uint32 u32ReqID,
                            dm_in int iStatus, dm_in const void *pvBody, dm_in size_t uBodyLen);

/* 向 DM 发送一条单向通知（线程安全，无需等待回包） */
int dm_plug_client_notify(dm_io dm_plug_client_t *pstCli, dm_in uint16 u16TopicID,
                          dm_in const void *pvData, dm_in size_t uLen);

/* 单线程模式（bBgThread=0）下泵一次事件循环最多等待 u32WaitMs 毫秒收取推送/反向请求 */
int dm_plug_client_poll(dm_io dm_plug_client_t *pstCli, dm_in uint32 u32WaitMs);

/* 释放 dm_plug_client_request 返回的响应体堆副本并清零结构体（幂等安全） */
void dm_plug_resp_free(dm_io dm_plug_resp_st *pstResp);

/* 优雅关闭连接、停止后台线程（若有）并释放会话句柄（严禁在回调线程内调用） */
void dm_plug_client_close(dm_io dm_plug_client_t *pstCli);

#ifdef __cplusplus
}
#endif

#endif /* DM_PLUG_CLIENT_H */
