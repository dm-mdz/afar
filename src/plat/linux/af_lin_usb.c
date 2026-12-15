/**
 ******************************************************************************
 * @file    af_lin_usb.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Linux 有线与 USB-C/Thunderbolt 直连网卡枚举、sysfs 探测与分类排序实现。
 ******************************************************************************
 */

#include "af_lin_int.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <net/if_arp.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define AF_LIN_USB_TMP_MAX (AF_WIRED_ADDR_MAX * 2u)

typedef struct af__lin_sys_meta
{
  char acDesc[192];
  uint32 u32IfType;
  bool_t bUp;
  bool_t bWifi;
  bool_t bVirtual;
} af__lin_sys_meta_st;

typedef struct af__lin_sock_ip
{
  char acIp[AF_WIRED_IP_LEN];
  bool_t bIpv6;
  bool_t bLinkLocal;
  bool_t bLoopback;
} af__lin_sock_ip_st;

/* ============================ 纯函数分类与排序 ============================ */

static bool_t af__lin_starts_ci(dm_in const char *pcStr, dm_in const char *pcPrefix)
{
  size_t i = 0u;

  if ((NULL == pcStr) || (NULL == pcPrefix) || ('\0' == pcPrefix[0]))
  {
    return DM_FALSE;
  }
  for (i = 0u; '\0' != pcPrefix[i]; i++)
  {
    unsigned char ucA = (unsigned char)pcStr[i];
    unsigned char ucB = (unsigned char)pcPrefix[i];
    if (('\0' == ucA) || (tolower(ucA) != tolower(ucB)))
    {
      return DM_FALSE;
    }
  }
  return DM_TRUE;
}

static bool_t af__lin_has_any_kw(dm_in const char *pcA, dm_in const char *pcB,
                                 dm_in const char *const *ppcKws, dm_in size_t uCnt)
{
  size_t i = 0u;

  for (i = 0u; i < uCnt; i++)
  {
    if ((NULL != af_lin_strcasestr(pcA, ppcKws[i])) || (NULL != af_lin_strcasestr(pcB, ppcKws[i])))
    {
      return DM_TRUE;
    }
  }
  return DM_FALSE;
}

static bool_t af__lin_is_excluded(dm_in const af_wired_if_desc_st *pstDesc)
{
  static const char *const k_apcBadKws[] = {
      "wi-fi", "wifi", "wireless", "wlan", "802.11", "airdrop", "awdl", "llw",
      "virtual", "vmware", "vbox", "hyper-v", "vethernet", "wsl", "loopback",
      "teredo", "isatap", "tap-", "wintun", "wireguard", "tailscale", "zerotier",
      "openvpn", "clash", "mihomo", "utun", "ipsec", "docker", "npcap", "bluetooth",
      "personal area network", "pdp_ip", "veth", "virbr", "br-", "cni", "flannel",
  };
  uint32 u32T = pstDesc->u32IfType;

  if ((!pstDesc->bUp) || pstDesc->bLoopback || pstDesc->bWifi || pstDesc->bVirtual)
  {
    return DM_TRUE;
  }
  if ((AF_IFTYPE_IEEE80211 == u32T) || (AF_IFTYPE_LOOPBACK == u32T) ||
      (AF_IFTYPE_TUNNEL == u32T) || (AF_IFTYPE_PROP_VIRTUAL == u32T) || (AF_IFTYPE_PPP == u32T))
  {
    return DM_TRUE;
  }
  if ((NULL == pstDesc->pcIp) || ('\0' == pstDesc->pcIp[0]) ||
      (0 == strcmp(pstDesc->pcIp, "0.0.0.0")) || (0 == strcmp(pstDesc->pcIp, "::")) ||
      (0 == strcmp(pstDesc->pcIp, "::1")) || (0 == strncmp(pstDesc->pcIp, "127.", 4u)))
  {
    return DM_TRUE;
  }
  return af__lin_has_any_kw(pstDesc->pcName, pstDesc->pcDesc, k_apcBadKws, ARRAY_SIZE(k_apcBadKws));
}

af_wired_kind_et af_plat_wired_classify(dm_in const af_wired_if_desc_st *pstDesc,
                                        dm_out uint32 *pu32Rank)
{
  static const char *const k_apcUsbKws[] = {
      "apple mobile device ethernet", "apple usb", "ipad", "usbncm", "usb ncm", "cdc ncm",
      "cdc_ncm", "ipheth", "rndis", "remote ndis", "usb-c", "usbc", "usb ethernet", "usb gigabit",
      "usb 10/100", "usb lan", "ax88179", "rtl8153", "rtl8156", "r8152",
  };
  static const char *const k_apcTbKws[] = {"thunderbolt", "usb4"};
  uint32 u32Rank = UINT32_MAX;
  uint32 u32Off = 0u;
  af_wired_kind_et eKind = AF_WIRED_KIND_NONE;

  if (NULL != pu32Rank) { *pu32Rank = UINT32_MAX; }
  if ((NULL == pstDesc) || af__lin_is_excluded(pstDesc)) { return AF_WIRED_KIND_NONE; }
  if (pstDesc->bIpv6) { u32Off += 5u; }
  if (pstDesc->bLinkLocal) { u32Off += pstDesc->bIpv6 ? 3u : 2u; }

  if (af__lin_starts_ci(pstDesc->pcName, "anpi") || af__lin_starts_ci(pstDesc->pcName, "usb") ||
      af__lin_starts_ci(pstDesc->pcName, "enx") ||
      af__lin_has_any_kw(pstDesc->pcName, pstDesc->pcDesc, k_apcUsbKws, ARRAY_SIZE(k_apcUsbKws)))
  {
    eKind = AF_WIRED_KIND_USB_NCM;
    u32Rank = 10u + u32Off;
  }
  else if (af__lin_starts_ci(pstDesc->pcName, "bridge") ||
           af__lin_has_any_kw(pstDesc->pcName, pstDesc->pcDesc, k_apcTbKws, ARRAY_SIZE(k_apcTbKws)))
  {
    eKind = AF_WIRED_KIND_THUNDERBOLT;
    u32Rank = 20u + u32Off;
  }
  else if ((0u == pstDesc->u32IfType) || (AF_IFTYPE_ETHERNET_CSMACD == pstDesc->u32IfType) ||
           (AF_IFTYPE_FASTETHER == pstDesc->u32IfType) ||
           (AF_IFTYPE_GIGABITETHERNET == pstDesc->u32IfType))
  {
    eKind = pstDesc->bLinkLocal ? AF_WIRED_KIND_LINK_LOCAL : AF_WIRED_KIND_ETHERNET;
    u32Rank = pstDesc->bLinkLocal ? (pstDesc->bIpv6 ? 45u : 40u) : (pstDesc->bIpv6 ? 35u : 30u);
  }
  if (NULL != pu32Rank) { *pu32Rank = u32Rank; }
  return eKind;
}

void af_plat_wired_sort(dm_io af_wired_addr_st *pastAddrs, dm_in uint32 u32Count)
{
  uint32 i = 0u;
  uint32 j = 0u;

  if ((NULL == pastAddrs) || (u32Count <= 1u))
  {
    return;
  }
  for (i = 1u; i < u32Count; i++)
  {
    af_wired_addr_st stKey = pastAddrs[i];
    j = i;
    while (j > 0u)
    {
      const af_wired_addr_st *pstPrev = &pastAddrs[j - 1u];
      bool_t bSwap = (pstPrev->u32Rank > stKey.u32Rank) ||
                     ((pstPrev->u32Rank == stKey.u32Rank) && (strcmp(pstPrev->acIp, stKey.acIp) > 0));
      if (!bSwap)
      {
        break;
      }
      pastAddrs[j] = *pstPrev;
      j--;
    }
    pastAddrs[j] = stKey;
  }
}

const char *af_plat_wired_kind_str(dm_in af_wired_kind_et eKind)
{
  switch (eKind)
  {
    case AF_WIRED_KIND_USB_NCM: return "usb_ncm";
    case AF_WIRED_KIND_THUNDERBOLT: return "thunderbolt";
    case AF_WIRED_KIND_ETHERNET: return "ethernet";
    case AF_WIRED_KIND_LINK_LOCAL: return "link_local";
    default: return "none";
  }
}

/* ============================ sysfs 与 getifaddrs 实网枚举 ============================ */

static bool_t af__lin_read_sys_str(dm_in const char *pcPath, dm_out char *pcOut, dm_in size_t uCap)
{
  int iFd = -1;
  ssize_t sN = 0;

  if ((NULL == pcPath) || (NULL == pcOut) || (uCap < 2u))
  {
    return DM_FALSE;
  }
  pcOut[0] = '\0';
  iFd = open(pcPath, O_RDONLY | O_CLOEXEC);
  if (iFd < 0)
  {
    return DM_FALSE;
  }
  sN = read(iFd, pcOut, uCap - 1u);
  (void)close(iFd);
  if (sN <= 0)
  {
    return DM_FALSE;
  }
  pcOut[(size_t)sN] = '\0';
  while ((sN > 0) && (('\n' == pcOut[(size_t)sN - 1u]) || ('\r' == pcOut[(size_t)sN - 1u])))
  {
    pcOut[(size_t)--sN] = '\0';
  }
  return DM_TRUE;
}

static bool_t af__lin_read_link_base(dm_in const char *pcPath, dm_out char *pcOut, dm_in size_t uCap)
{
  char acRaw[AF_PATH_MAX];
  const char *pcSlash = NULL;
  ssize_t sN = readlink(pcPath, acRaw, sizeof(acRaw) - 1u);

  if ((NULL == pcOut) || (0u == uCap))
  {
    return DM_FALSE;
  }
  pcOut[0] = '\0';
  if ((sN <= 0) || ((size_t)sN >= sizeof(acRaw)))
  {
    return DM_FALSE;
  }
  acRaw[(size_t)sN] = '\0';
  pcSlash = strrchr(acRaw, '/');
  snprintf(pcOut, uCap, "%s", (NULL != pcSlash) ? (pcSlash + 1) : acRaw);
  return ('\0' != pcOut[0]) ? DM_TRUE : DM_FALSE;
}

static void af__lin_append_desc(dm_io char *pcDesc, dm_in size_t uCap, dm_in const char *pcTok)
{
  size_t uLen = 0u;

  if ((NULL == pcTok) || ('\0' == pcTok[0]))
  {
    return;
  }
  uLen = strlen(pcDesc);
  if (uLen > 0u)
  {
    snprintf(pcDesc + uLen, uCap - uLen, " %s", pcTok);
  }
  else
  {
    snprintf(pcDesc, uCap, "%s", pcTok);
  }
}

static void af__lin_probe_sys_meta(dm_in const char *pcIf, dm_in unsigned int uFlags,
                                   dm_out af__lin_sys_meta_st *pstMeta)
{
  char acPath[256];
  char acVal[256];
  char acLink[AF_PATH_MAX];
  struct stat stSb;
  ssize_t sLink = 0;

  memset(pstMeta, 0, sizeof(*pstMeta));
  pstMeta->bUp = (0u != (uFlags & IFF_UP)) ? DM_TRUE : DM_FALSE;

  snprintf(acPath, sizeof(acPath), "/sys/class/net/%s/operstate", pcIf);
  if (af__lin_read_sys_str(acPath, acVal, sizeof(acVal)))
  {
    if ((0 == strcmp(acVal, "down")) || (0 == strcmp(acVal, "notpresent")) ||
        (0 == strcmp(acVal, "lowerlayerdown")))
    {
      pstMeta->bUp = DM_FALSE;
    }
    else if ((0 == strcmp(acVal, "unknown")) && (0u == (uFlags & IFF_RUNNING)))
    {
      pstMeta->bUp = DM_FALSE;
    }
  }

  snprintf(acPath, sizeof(acPath), "/sys/class/net/%s/type", pcIf);
  if (af__lin_read_sys_str(acPath, acVal, sizeof(acVal)))
  {
    unsigned long ulType = strtoul(acVal, NULL, 10);
    if (ARPHRD_ETHER == ulType) { pstMeta->u32IfType = AF_IFTYPE_ETHERNET_CSMACD; }
    else if (ARPHRD_LOOPBACK == ulType) { pstMeta->u32IfType = AF_IFTYPE_LOOPBACK; }
    else if (ARPHRD_PPP == ulType) { pstMeta->u32IfType = AF_IFTYPE_PPP; }
    else if ((ARPHRD_NONE == ulType) || (ARPHRD_TUNNEL == ulType) || (ARPHRD_TUNNEL6 == ulType))
    {
      pstMeta->u32IfType = AF_IFTYPE_TUNNEL;
    }
  }

  snprintf(acPath, sizeof(acPath), "/sys/class/net/%s/wireless", pcIf);
  if (0 == stat(acPath, &stSb)) { pstMeta->bWifi = DM_TRUE; }
  snprintf(acPath, sizeof(acPath), "/sys/class/net/%s/phy80211", pcIf);
  if (0 == stat(acPath, &stSb)) { pstMeta->bWifi = DM_TRUE; }
  snprintf(acPath, sizeof(acPath), "/sys/class/net/%s/uevent", pcIf);
  if (af__lin_read_sys_str(acPath, acVal, sizeof(acVal)) &&
      (NULL != af_lin_strcasestr(acVal, "DEVTYPE=wlan")))
  {
    pstMeta->bWifi = DM_TRUE;
  }

  snprintf(acPath, sizeof(acPath), "/sys/class/net/%s/device/driver", pcIf);
  if (af__lin_read_link_base(acPath, acVal, sizeof(acVal)))
  {
    af__lin_append_desc(pstMeta->acDesc, sizeof(pstMeta->acDesc), acVal);
  }
  snprintf(acPath, sizeof(acPath), "/sys/class/net/%s/device/subsystem", pcIf);
  if (af__lin_read_link_base(acPath, acVal, sizeof(acVal)))
  {
    if (0 == strcmp(acVal, "usb"))
    {
      af__lin_append_desc(pstMeta->acDesc, sizeof(pstMeta->acDesc), "usb ethernet");
    }
    else
    {
      af__lin_append_desc(pstMeta->acDesc, sizeof(pstMeta->acDesc), acVal);
    }
  }

  snprintf(acPath, sizeof(acPath), "/sys/class/net/%s", pcIf);
  sLink = readlink(acPath, acLink, sizeof(acLink) - 1u);
  if ((sLink > 0) && ((size_t)sLink < sizeof(acLink)))
  {
    acLink[(size_t)sLink] = '\0';
    if ((NULL != strstr(acLink, "/devices/virtual/")) &&
        (NULL == af_lin_strcasestr(pstMeta->acDesc, "thunderbolt")))
    {
      pstMeta->bVirtual = DM_TRUE;
    }
  }
}

static bool_t af__lin_format_sockaddr(dm_in const struct sockaddr *pstSa,
                                      dm_out af__lin_sock_ip_st *pstOut)
{
  memset(pstOut, 0, sizeof(*pstOut));
  if (NULL == pstSa)
  {
    return DM_FALSE;
  }
  if (AF_INET == pstSa->sa_family)
  {
    const struct sockaddr_in *pstIn = (const struct sockaddr_in *)(const void *)pstSa;
    uint32 u32Ip = ntohl(pstIn->sin_addr.s_addr);
    if ((0u == u32Ip) ||
        (NULL == inet_ntop(AF_INET, &pstIn->sin_addr, pstOut->acIp, sizeof(pstOut->acIp))))
    {
      return DM_FALSE;
    }
    pstOut->bLoopback = (127u == (u32Ip >> 24)) ? DM_TRUE : DM_FALSE;
    pstOut->bLinkLocal = (0xA9FE0000u == (u32Ip & 0xFFFF0000u)) ? DM_TRUE : DM_FALSE;
    return DM_TRUE;
  }
  if (AF_INET6 == pstSa->sa_family)
  {
    const struct sockaddr_in6 *pstIn6 = (const struct sockaddr_in6 *)(const void *)pstSa;
    if (IN6_IS_ADDR_MULTICAST(&pstIn6->sin6_addr) || IN6_IS_ADDR_UNSPECIFIED(&pstIn6->sin6_addr))
    {
      return DM_FALSE;
    }
    if (NULL == inet_ntop(AF_INET6, &pstIn6->sin6_addr, pstOut->acIp, sizeof(pstOut->acIp)))
    {
      return DM_FALSE;
    }
    pstOut->bIpv6 = DM_TRUE;
    pstOut->bLoopback = IN6_IS_ADDR_LOOPBACK(&pstIn6->sin6_addr) ? DM_TRUE : DM_FALSE;
    pstOut->bLinkLocal = IN6_IS_ADDR_LINKLOCAL(&pstIn6->sin6_addr) ? DM_TRUE : DM_FALSE;
    return DM_TRUE;
  }
  return DM_FALSE;
}

static void af__lin_upsert_candidate(dm_io af_wired_addr_st *pastBuf, dm_io uint32 *pu32Cnt,
                                     dm_in uint32 u32Cap, dm_in const af_wired_addr_st *pstItem)
{
  uint32 i = 0u;

  for (i = 0u; i < *pu32Cnt; i++)
  {
    if (0 == strcmp(pastBuf[i].acIp, pstItem->acIp))
    {
      if (pstItem->u32Rank < pastBuf[i].u32Rank)
      {
        pastBuf[i] = *pstItem;
      }
      return;
    }
  }
  if (*pu32Cnt < u32Cap)
  {
    pastBuf[*pu32Cnt] = *pstItem;
    (*pu32Cnt)++;
  }
}

uint32 af_plat_wired_addrs(dm_out af_wired_addr_st *pastOut, dm_in uint32 u32Cap)
{
  struct ifaddrs *pstList = NULL;
  const struct ifaddrs *pstCur = NULL;
  af_wired_addr_st astTmp[AF_LIN_USB_TMP_MAX];
  uint32 u32Found = 0u;
  uint32 u32Copy = 0u;

  if ((NULL == pastOut) || (0u == u32Cap))
  {
    return 0u;
  }
  if (0 != getifaddrs(&pstList))
  {
    return 0u;
  }
  for (pstCur = pstList; NULL != pstCur; pstCur = pstCur->ifa_next)
  {
    af__lin_sock_ip_st stIp;
    af__lin_sys_meta_st stMeta;
    af_wired_if_desc_st stDesc;
    af_wired_addr_st stItem;
    uint32 u32Rank = UINT32_MAX;
    af_wired_kind_et eKind = AF_WIRED_KIND_NONE;

    if ((NULL == pstCur->ifa_name) || (NULL == pstCur->ifa_addr))
    {
      continue;
    }
    if (!af__lin_format_sockaddr(pstCur->ifa_addr, &stIp))
    {
      continue;
    }
    af__lin_probe_sys_meta(pstCur->ifa_name, pstCur->ifa_flags, &stMeta);
    memset(&stDesc, 0, sizeof(stDesc));
    stDesc.pcName = pstCur->ifa_name;
    stDesc.pcDesc = stMeta.acDesc;
    stDesc.pcIp = stIp.acIp;
    stDesc.u32IfType = stMeta.u32IfType;
    stDesc.bUp = stMeta.bUp;
    stDesc.bLoopback = (stIp.bLoopback || (0u != (pstCur->ifa_flags & IFF_LOOPBACK))) ? DM_TRUE : DM_FALSE;
    stDesc.bWifi = stMeta.bWifi;
    stDesc.bVirtual = stMeta.bVirtual;
    stDesc.bIpv6 = stIp.bIpv6;
    stDesc.bLinkLocal = stIp.bLinkLocal;
    eKind = af_plat_wired_classify(&stDesc, &u32Rank);
    if (AF_WIRED_KIND_NONE == eKind)
    {
      continue;
    }
    memset(&stItem, 0, sizeof(stItem));
    snprintf(stItem.acIp, sizeof(stItem.acIp), "%s", stIp.acIp);
    snprintf(stItem.acIfName, sizeof(stItem.acIfName), "%s", pstCur->ifa_name);
    stItem.u32Rank = u32Rank;
    stItem.eKind = eKind;
    stItem.bIpv6 = stIp.bIpv6;
    stItem.bLinkLocal = stIp.bLinkLocal;
    af__lin_upsert_candidate(astTmp, &u32Found, AF_LIN_USB_TMP_MAX, &stItem);
  }
  freeifaddrs(pstList);
  af_plat_wired_sort(astTmp, u32Found);
  u32Copy = (u32Found < u32Cap) ? u32Found : u32Cap;
  if (u32Copy > 0u)
  {
    memcpy(pastOut, astTmp, (size_t)u32Copy * sizeof(af_wired_addr_st));
  }
  return u32Copy;
}
