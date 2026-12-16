# dm_plug — DM 外部插件客户端库（双方案）

> **Language**: **中文** | [English](README.en.md)

`dm_plug` 提供两套按需选择的客户端接入库，供外部进程与运行中的 DM 服务端通信。两套方案均**严禁链接 `libdm`**，对外头文件 0 `<uv.h>` / 0 `mbedtls` 泄露。

## 方案对比与产物

| 方案 | CMake 目标 | 依赖 | 传输能力 | 适用宿主 |
| --- | --- | --- | --- | --- |
| **方案 A（纯协议引擎）** | `dm_plug`（共享）<br>`dm_plug_static`（静态） | 仅 `libc` | 由宿主注入 `pfSend` 与 `dm_plug_on_bytes` | 自带网络栈 / 事件循环（Qt、Asio、嵌入式等） |
| **方案 B（完整客户端）** | `dm_plug_full`（共享）<br>`dm_plug_full_static`（静态） | `dm_plug_static` + `libuv` + 可选 `mbedTLS` | 内置 TCP / UDP / IPC / TLS 1.2–1.3（含双向 mTLS） | 外部 C/C++ 工具、运维终端、业务微服务 |

> 提示：在 Windows / MinGW 或同时存在动态/静态库产物目录中，若需显式静态链接，请直接链接 `dm_plug_static` / `dm_plug_full_static` 目标（或指定 `.a`/`.lib` 路径）。

---

## 线协议（单一事实源 `<dm/frame.h>`）

所有协议共用的 **16 字节定长可扩展基本头**（大端网络序），按 `hlen * 4` 兼容扩展头：

```text
偏移  长度  字段
 0     2    magic       固定 0xD44D
 2     1    ver_hlen    高 4 位 ver=1；低 4 位 hlen（单位 4B，基本头为 4 => 16B）
 3     1    flag        bit0~1=type(0:REQ, 1:RESP, 2:NOTIFY)；bit2=FRAG(保留)；bit3=EXT
 4     4    u32Field    REQ: [opID:16][subOp:16]
                        RESP: i32Status（零子头直读业务状态码）
                        NOTIFY: [topicID:16][subID:16]
 8     4    u32ReqID    REQ/RESP 流水号；NOTIFY 推送序号
12     4    u32Len      有效载荷长度（默认上限 DM_PLUG_FRAME_MAX = 1MB）
16     N    payload     扩展头（若有）+ TLV 业务载荷
```

收到非法魔数、非法版本/标志位或超长帧时，协议机立即丢弃半包并触发 `pfOnWireError(DM_PLUG_ERR_WIRE)`，交由宿主或客户端层断链处理。

---

## 方案 A：`#include <plug.h>`（纯 libc，无锁全双工）

宿主只需负责网络收发与连接状态通知，其余封帧、切帧、64 槽 O(1) 代次在途匹配、三路分发（`REQ`/`RESP`/`NOTIFY`）均由 `dm_plug` 完成：

```c
#include <plug.h>

static int host_send(void *pvUser, const void *pvHead, size_t uHeadLen,
                     const void *pvBody, size_t uBodyLen)
{
  /* 两段零拷贝写入底层 socket / writev，返回 0 表示成功 */
  return 0;
}

static void on_resp(void *pvUser, int iStatus, const uint8 *pu8Body, size_t uBodyLen)
{
  /* iStatus == 0 为成功；pu8Body 仅在回调期间有效 */
}

dm_plug_transport_st stTr = {
    .pfSend        = host_send,
    .pfOnWireError = host_wire_err,
    .pfOnReq       = host_on_reverse_req, /* 可选：NULL 自动回复 DM_PLUG_ERR_UNSUP */
    .pfOnNotify    = host_on_notify,      /* 可选 */
    .pvUserdata    = pvUser,
};

dm_plug_t *pstPlug = dm_plug_create(&stTr);
dm_plug_on_connected(pstPlug);

dm_plug_req_opt_st stOpt = {
    .u16OpID    = 0x0001u,
    .u16SubOp   = 0u,
    .pvBody     = pvTlv,
    .uBodyLen   = uTlvLen,
    .pfOnResp   = on_resp,
    .pvUserdata = pvUser,
};
uint32 u32ReqID = 0;
dm_plug_request(pstPlug, &stOpt, &u32ReqID);
/* 支持随时 dm_plug_request_cancel / dm_plug_response / dm_plug_notify */
```

**线程与生命周期约束（方案 A）**：
- 内部刻意无锁，所有 `dm_plug_*` 须在宿主同一事件线程调用。
- `dm_plug_on_disconnected()` 会将所有在途请求统一回调 `DM_PLUG_ERR_NOT_CON`，避免调用方永久挂起。
- 回调内禁止调用 `dm_plug_destroy()`。

---

## 方案 B：`#include <plug_client.h>`（开箱 4 协议 + 双线程模式）

方案 B 在方案 A 之上封装了独立 `libuv` 事件循环与可选 `mbedTLS` 会话，通过不透明指针 `dm_plug_client_t *` 隐藏全部底层依赖。

支持 4 种传输协议：
- `DM_PLUG_PROTO_TCP (1)`：IPv4/IPv6 流式 TCP（默认端口 `37373`）
- `DM_PLUG_PROTO_UDP (2)`：IPv4/IPv6 数据报 UDP
- `DM_PLUG_PROTO_IPC (3)`：本地 Unix Domain Socket / Windows Named Pipe（`pcHost` 填路径，`u16Port` 填 `0`）
- `DM_PLUG_PROTO_TLS (5)`：TLS 1.2/1.3 加密流（支持 `dm_plug_tls_opt_st` CA 校验、SNI、双向 mTLS，私钥释放自动擦零）

支持 2 种线程模型：
- `bBgThread = 0`（默认）：单线程 0 锁，在 `dm_plug_client_request()` 与 `dm_plug_client_poll()` 期间驱动内部事件循环。
- `bBgThread = 1`：启动 1 条后台 IO 线程，支持多业务线程并发调用同步 `dm_plug_client_request()`，同时实时回调穿插到达的 `pfOnNotify` 与反向 `pfOnReq`。

```c
#include <plug_client.h>

int iErr = 0;
dm_plug_client_opt_st stOpt = {0};
stOpt.u16Proto     = DM_PLUG_PROTO_TCP;
stOpt.pcHost       = "127.0.0.1";
stOpt.u16Port      = DM_PLUG_DEFAULT_PORT;
stOpt.u32ConnectMs = DM_PLUG_DEFAULT_CONNECT_MS;
stOpt.bBgThread    = 0;

dm_plug_client_t *pstCli = dm_plug_client_open(&stOpt, &iErr);
if (pstCli != NULL)
{
  dm_plug_req_st stReq = {
      .u16OpID      = 0x0001u,
      .u16SubOp     = 0u,
      .pvReq        = NULL,
      .uReqLen      = 0,
      .u32TimeoutMs = 5000u,
  };
  dm_plug_resp_st stResp = {0};
  if (dm_plug_client_request(pstCli, &stReq, &stResp) == DM_PLUG_OK)
  {
    /* 读取 stResp.iStatus / stResp.pu8Body / stResp.uLen */
    dm_plug_resp_free(&stResp);
  }
  dm_plug_client_close(pstCli);
}
```

**线程约束（方案 B）**：
- `bBgThread = 1` 时，`pfOnNotify` / `pfOnReq` / `pfOnConn` 在后台 IO 线程执行；严禁在回调内调用 `dm_plug_client_close()`（防自 join 死锁）。
- `dm_plug_client_request()` 返回的 `stResp.pu8Body` 须由调用方调用 `dm_plug_resp_free(&stResp)` 释放。
