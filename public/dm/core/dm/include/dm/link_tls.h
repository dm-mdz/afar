/**
 ******************************************************************************
 * @file    link_tls.h
 * @brief   dm 内置 TLS(5) 传输协议专属配置头（0 污染 link.h，0 mbedTLS 头文件泄露）。
 *
 * 线程约束：dm_link_tls_config_set() 仅在 dm_default_loop() 主线程调用；
 * 支持运行期证书热更新（底层采用引用计数不可变配置对象，已建立活跃连接不受影响、0 UAF）。
 ******************************************************************************
 */
#ifndef DM_LINK_TLS_H
#define DM_LINK_TLS_H

#include <dm/type.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* TLS 证书与校验策略参数（支持单向 TLS 与双向 mTLS） */
typedef struct dm_link_tls_opt
{
  const char *pcCertPem; /* 本端证书 PEM 路径（服务端必填；mTLS 客户端必填，单向客户端可 NULL） */
  const char *pcKeyPem;  /* 本端私钥 PEM 路径（与 pcCertPem 配对，释放时自动擦零内存） */
  const char *pcCaPem;   /* 可信 CA 证书 PEM 路径（校验对端证书用；不校验时可 NULL） */
  const char *pcServerName; /* 客户端期望服务端 SNI 域名（单向/双向客户端可选，可 NULL） */
  uint8 bVerifyPeer;        /* 1=强制校验对端证书（生产默认）；0=仅本地开发自签测试 */
} dm_link_tls_opt_st;

/* 配置或热更新内置 TLS(5) 协议的证书、CA 与校验策略（listen/dial TLS 前调用） */
int dm_link_tls_config_set(dm_in const dm_link_tls_opt_st *pstOpt);

#ifdef __cplusplus
}
#endif

#endif /* DM_LINK_TLS_H */
