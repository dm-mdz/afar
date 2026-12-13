/**
 ******************************************************************************
 * @file    af_plat_usb.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AF-021 USB-C/有线直连网卡发现、分类排序与零驱动平台隔离接口（纯 C）。
 ******************************************************************************
 */
#ifndef AF_PLAT_USB_H
#define AF_PLAT_USB_H

#include <dm/type.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define AF_WIRED_ADDR_MAX 16u
#define AF_WIRED_IP_LEN   64u
#define AF_WIRED_IF_LEN   64u

/* IANA 常见接口类型常量（与 Windows MIB_IF_TYPE / IF_TYPE 对齐，零平台头泄露） */
#define AF_IFTYPE_ETHERNET_CSMACD 6u
#define AF_IFTYPE_PPP             23u
#define AF_IFTYPE_LOOPBACK        24u
#define AF_IFTYPE_PROP_VIRTUAL    53u
#define AF_IFTYPE_FASTETHER       62u
#define AF_IFTYPE_IEEE80211       71u
#define AF_IFTYPE_GIGABITETHERNET 117u
#define AF_IFTYPE_TUNNEL          131u

typedef enum af_wired_kind
{
  AF_WIRED_KIND_NONE = 0,        /* 非有线（Wi-Fi/虚拟/回环/未就绪） */
  AF_WIRED_KIND_USB_NCM = 1,     /* Apple Mobile Device Ethernet / USB-C NCM / RNDIS */
  AF_WIRED_KIND_THUNDERBOLT = 2, /* Thunderbolt / USB4 网桥 */
  AF_WIRED_KIND_ETHERNET = 3,    /* 物理有线以太网（LAN IPv4/IPv6） */
  AF_WIRED_KIND_LINK_LOCAL = 4   /* 有线链路本地地址（169.254.x.x / fe80::） */
} af_wired_kind_et;

typedef struct af_wired_addr
{
  char acIp[AF_WIRED_IP_LEN];     /* 纯 IP 字面量（IPv6 链路本地不含宿主局部 %zone） */
  char acIfName[AF_WIRED_IF_LEN]; /* 适配器名或 BSD 接口名 */
  uint32 u32Rank;                 /* 越小越优先：10..18 USB > 20..28 TB > 30..35 Eth > 40..45 LL */
  af_wired_kind_et eKind;
  bool_t bIpv6;
  bool_t bLinkLocal;
} af_wired_addr_st;

typedef struct af_wired_if_desc
{
  const char *pcName; /* 适配器友好名或 BSD 接口名（如 en5 / bridge0） */
  const char *pcDesc; /* 硬件描述或 IOKit 媒体名 */
  const char *pcIp;   /* IP 字面量（不含端口） */
  uint32 u32IfType;   /* IANA ifType（0 表示由平台名称/标志判定） */
  bool_t bUp;         /* 接口已启用且链路就绪 */
  bool_t bLoopback;
  bool_t bWifi;
  bool_t bVirtual;
  bool_t bIpv6;
  bool_t bLinkLocal;
} af_wired_if_desc_st;

/**
 * @brief 枚举本机活跃有线直连地址并按优先级排序（USB NCM > Thunderbolt > Ethernet > Link-Local）。
 * @param pastOut 输出数组，允许为 NULL（返回 0）。
 * @param u32Cap  输出数组容量（建议 AF_WIRED_ADDR_MAX）。
 * @return 实际写入的地址条数（<= u32Cap）。
 */
uint32 af_plat_wired_addrs(dm_out af_wired_addr_st *pastOut, dm_in uint32 u32Cap);

/**
 * @brief 对单条网卡/地址描述符执行纯函数分类与打分（供平台层复用与单元测试验证）。
 * @param pstDesc  待分类的网卡与地址描述符。
 * @param pu32Rank 可选输出排序分值（越小越优先；无效地址返回 UINT32_MAX）。
 * @return 有线类别；非有线或应忽略的接口返回 AF_WIRED_KIND_NONE。
 */
af_wired_kind_et af_plat_wired_classify(dm_in const af_wired_if_desc_st *pstDesc,
                                        dm_out uint32 *pu32Rank);

/**
 * @brief 按 u32Rank 升序（同分按字典序稳定）对有线地址列表原地排序。
 * @param pastAddrs 待排序地址数组。
 * @param u32Count  有效元素个数。
 */
void af_plat_wired_sort(dm_io af_wired_addr_st *pastAddrs, dm_in uint32 u32Count);

/**
 * @brief 将有线类别枚举转为静态短字符串（供 /status JSON 与日志输出）。
 * @param eKind 有线类别枚举。
 * @return "usb_ncm" / "thunderbolt" / "ethernet" / "link_local" / "none"。
 */
const char *af_plat_wired_kind_str(dm_in af_wired_kind_et eKind);

#ifdef __cplusplus
}
#endif

#endif /* AF_PLAT_USB_H */
