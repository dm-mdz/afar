# dm_plug — DM External Plugin Client Libraries (Dual-Tier)

> **Language**: [中文](README.md) | **English**

`dm_plug` provides two client-side libraries for external processes to communicate with a running DM server. Both tiers strictly **never link `libdm`**, and their public headers leak **zero `<uv.h>` / zero `mbedtls` symbols**.

## Tier Comparison & Targets

| Tier | CMake Targets | Dependencies | Transport | Target Host |
| --- | --- | --- | --- | --- |
| **Tier A (Pure Protocol Engine)** | `dm_plug` (shared)<br>`dm_plug_static` (static) | `libc` only | Host supplies `pfSend` and feeds `dm_plug_on_bytes` | Hosts with their own network stack / loop (Qt, Asio, embedded) |
| **Tier B (Full Client)** | `dm_plug_full` (shared)<br>`dm_plug_full_static` (static) | `dm_plug_static` + `libuv` + optional `mbedTLS` | Built-in TCP / UDP / IPC / TLS 1.2–1.3 (with mutual mTLS) | Standalone C/C++ tools, CLIs, external microservices |

> Tip: On Windows / MinGW or in directories containing both shared and static libraries, link `dm_plug_static` / `dm_plug_full_static` explicitly when static linking is desired.

---

## Wire Protocol (Single Source of Truth: `<dm/frame.h>`)

All protocols share the same **16-byte fixed extensible big-endian header**, with forward-compatible `hlen * 4` extension header skipping:

```text
Offset  Size  Field
  0      2    magic      Fixed 0xD44D
  2      1    ver_hlen   High 4 bits ver=1; low 4 bits hlen (in 4B words; base=4 => 16B)
  3      1    flag       bit0..1=type(0:REQ, 1:RESP, 2:NOTIFY); bit2=FRAG(reserved); bit3=EXT
  4      4    u32Field   REQ: [opID:16][subOp:16]
                         RESP: i32Status (direct status code, zero sub-header)
                         NOTIFY: [topicID:16][subID:16]
  8      4    u32ReqID   REQ/RESP correlation ID; NOTIFY sequence number
 12      4    u32Len     Payload length in bytes (default max DM_PLUG_FRAME_MAX = 1MB)
 16      N    payload    Optional extension header + TLV business payload
```

Invalid magic, unsupported version/flags, or oversized frames immediately drop the partial buffer and invoke `pfOnWireError(DM_PLUG_ERR_WIRE)`.

---

## Tier A: `#include <plug.h>` (Pure libc, Lock-Free Full-Duplex)

The host owns socket I/O and connection lifecycle; `dm_plug` handles framing, stream reassembly, a 64-slot O(1) generational in-flight table, and 3-way dispatch (`REQ` / `RESP` / `NOTIFY`):

```c
#include <plug.h>

static int host_send(void *pvUser, const void *pvHead, size_t uHeadLen,
                     const void *pvBody, size_t uBodyLen)
{
  /* Two-segment zero-copy write to socket / writev; return 0 on success */
  return 0;
}

static void on_resp(void *pvUser, int iStatus, const uint8 *pu8Body, size_t uBodyLen)
{
  /* iStatus == 0 on success; pu8Body is valid only for the duration of this callback */
}

dm_plug_transport_st stTr = {
    .pfSend        = host_send,
    .pfOnWireError = host_wire_err,
    .pfOnReq       = host_on_reverse_req, /* optional: NULL auto-replies DM_PLUG_ERR_UNSUP */
    .pfOnNotify    = host_on_notify,      /* optional */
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
/* Also supports dm_plug_request_cancel / dm_plug_response / dm_plug_notify */
```

**Threading & Lifecycle Contract (Tier A)**:
- Intentionally lock-free: call all `dm_plug_*` APIs from the host's single event thread.
- `dm_plug_on_disconnected()` fails all pending in-flight requests with `DM_PLUG_ERR_NOT_CON` so callers never hang.
- Never call `dm_plug_destroy()` from inside a callback.

---

## Tier B: `#include <plug_client.h>` (4 Protocols + Dual Thread Modes)

Tier B wraps Tier A with an internal `libuv` loop and optional `mbedTLS` session behind an opaque `dm_plug_client_t *` handle.

Supported protocols:
- `DM_PLUG_PROTO_TCP (1)`: IPv4/IPv6 TCP stream (default port `37373`)
- `DM_PLUG_PROTO_UDP (2)`: IPv4/IPv6 UDP datagram
- `DM_PLUG_PROTO_IPC (3)`: Local Unix Domain Socket / Windows Named Pipe (`pcHost` = path, `u16Port = 0`)
- `DM_PLUG_PROTO_TLS (5)`: TLS 1.2/1.3 encrypted stream (CA verification, SNI, mutual mTLS, private key zeroization via `dm_plug_tls_opt_st`)

Supported threading modes:
- `bBgThread = 0` (default): single-threaded, lock-free; pumps its internal loop during `dm_plug_client_request()` and `dm_plug_client_poll()`.
- `bBgThread = 1`: spawns 1 background IO thread, supporting concurrent synchronous `dm_plug_client_request()` calls from multiple business threads alongside real-time `pfOnNotify` and reverse `pfOnReq` callbacks.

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
    /* Inspect stResp.iStatus / stResp.pu8Body / stResp.uLen */
    dm_plug_resp_free(&stResp);
  }
  dm_plug_client_close(pstCli);
}
```

**Threading Contract (Tier B)**:
- When `bBgThread = 1`, `pfOnNotify`, `pfOnReq`, and `pfOnConn` execute on the background IO thread; never call `dm_plug_client_close()` from inside those callbacks (prevents self-join deadlock).
- Always release `stResp.pu8Body` with `dm_plug_resp_free(&stResp)`.
