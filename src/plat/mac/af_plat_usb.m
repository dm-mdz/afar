/**
 ******************************************************************************
 * @file    af_plat_usb.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AF-021 macOS USB-C/有线直连网卡枚举与分类排序（getifaddrs + IOKit 零驱动实现）。
 ******************************************************************************
 */

#include <dm.h>
#include "plat/af_plat_usb.h"
#include "plat/af_objc_undef.h"

#import <CoreFoundation/CoreFoundation.h>
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>

#include <arpa/inet.h>
#include <ctype.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <net/if_media.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#define AF_MAC_USB_TMP_MAX (AF_WIRED_ADDR_MAX * 2u)

static bool_t af__mac_contains_ci(dm_in const char *pcHay, dm_in const char *pcNeed)
{
  size_t uLen = 0u;
  size_t i = 0u;
  if ((NULL == pcHay) || (NULL == pcNeed) || ('\0' == pcNeed[0])) { return DM_FALSE; }
  uLen = strlen(pcNeed);
  for (; '\0' != *pcHay; pcHay++)
  {
    for (i = 0u; i < uLen; i++)
    {
      unsigned char ucA = (unsigned char)pcHay[i];
      unsigned char ucB = (unsigned char)pcNeed[i];
      if (('\0' == ucA) || (tolower(ucA) != tolower(ucB))) { break; }
    }
    if (i == uLen) { return DM_TRUE; }
  }
  return DM_FALSE;
}

static bool_t af__mac_has_any_kw(dm_in const char *pcA, dm_in const char *pcB,
                                 dm_in const char *const *ppcKws, dm_in size_t uCnt)
{
  size_t i = 0u;
  for (i = 0u; i < uCnt; i++)
  {
    if (af__mac_contains_ci(pcA, ppcKws[i]) || af__mac_contains_ci(pcB, ppcKws[i])) { return DM_TRUE; }
  }
  return DM_FALSE;
}

static bool_t af__mac_is_excluded(dm_in const af_wired_if_desc_st *pstD)
{
  static const char *const k_apcBad[] = {
      "wi-fi", "wifi", "wireless", "wlan", "802.11", "airdrop", "awdl", "llw",
      "virtual", "vmware", "vbox", "hyper-v", "vethernet", "wsl", "loopback",
      "utun", "ipsec", "gif", "stf", "pdp_ip", "vmenet", "feth", "tailscale",
      "wireguard", "zerotier", "clash", "mihomo", "docker", "bluetooth",
  };
  uint32 u32T = pstD->u32IfType;
  if ((!pstD->bUp) || pstD->bLoopback || pstD->bWifi || pstD->bVirtual) { return DM_TRUE; }
  if ((AF_IFTYPE_IEEE80211 == u32T) || (AF_IFTYPE_LOOPBACK == u32T) ||
      (AF_IFTYPE_TUNNEL == u32T) || (AF_IFTYPE_PROP_VIRTUAL == u32T) ||
      (AF_IFTYPE_PPP == u32T)) { return DM_TRUE; }
  if ((NULL == pstD->pcIp) || ('\0' == pstD->pcIp[0]) || (0 == strcmp(pstD->pcIp, "0.0.0.0")) ||
      (0 == strcmp(pstD->pcIp, "::")) || (0 == strcmp(pstD->pcIp, "::1")) ||
      (0 == strncmp(pstD->pcIp, "127.", 4u))) { return DM_TRUE; }
  return af__mac_has_any_kw(pstD->pcName, pstD->pcDesc, k_apcBad, ARRAY_SIZE(k_apcBad));
}

af_wired_kind_et af_plat_wired_classify(dm_in const af_wired_if_desc_st *pstDesc,
                                        dm_out uint32 *pu32Rank)
{
  static const char *const k_apcUsb[] = {
      "apple mobile device ethernet", "apple usb", "ipad", "usbncm", "usb ncm", "cdc ncm",
      "rndis", "remote ndis", "usb-c", "usbc", "usb ethernet", "usb gigabit",
      "usb 10/100", "usb lan", "ax88179", "rtl8153", "rtl8156",
  };
  static const char *const k_apcTb[] = {"thunderbolt", "usb4"};
  uint32 u32Rank = UINT32_MAX;
  uint32 u32Off = 0u;
  af_wired_kind_et eKind = AF_WIRED_KIND_NONE;

  if (NULL != pu32Rank) { *pu32Rank = UINT32_MAX; }
  if ((NULL == pstDesc) || af__mac_is_excluded(pstDesc)) { return AF_WIRED_KIND_NONE; }
  if (pstDesc->bIpv6) { u32Off += 5u; }
  if (pstDesc->bLinkLocal) { u32Off += pstDesc->bIpv6 ? 3u : 2u; }

  if (((NULL != pstDesc->pcName) && ((0 == strncmp(pstDesc->pcName, "anpi", 4u)) ||
                                     (0 == strncmp(pstDesc->pcName, "usb", 3u)))) ||
      af__mac_has_any_kw(pstDesc->pcName, pstDesc->pcDesc, k_apcUsb, ARRAY_SIZE(k_apcUsb)))
  {
    eKind = AF_WIRED_KIND_USB_NCM;
    u32Rank = 10u + u32Off;
  }
  else if (((NULL != pstDesc->pcName) && (0 == strncmp(pstDesc->pcName, "bridge", 6u))) ||
           af__mac_has_any_kw(pstDesc->pcName, pstDesc->pcDesc, k_apcTb, ARRAY_SIZE(k_apcTb)))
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
  if ((NULL == pastAddrs) || (u32Count <= 1u)) { return; }
  for (i = 1u; i < u32Count; i++)
  {
    af_wired_addr_st stKey = pastAddrs[i];
    j = i;
    while (j > 0u)
    {
      const af_wired_addr_st *pstP = &pastAddrs[j - 1u];
      bool_t bSwap = (pstP->u32Rank > stKey.u32Rank) ||
                     ((pstP->u32Rank == stKey.u32Rank) && (strcmp(pstP->acIp, stKey.acIp) > 0));
      if (!bSwap) { break; }
      pastAddrs[j] = *pstP;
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

static bool_t af__mac_copy_iokit_str(dm_in io_service_t uSvc, dm_in CFStringRef pKey,
                                     dm_out char *pcOut, dm_in size_t uCap)
{
  CFTypeRef pVal = IORegistryEntrySearchCFProperty(
      uSvc, kIOServicePlane, pKey, kCFAllocatorDefault,
      kIORegistryIterateRecursively | kIORegistryIterateParents);
  bool_t bOk = DM_FALSE;
  if (NULL == pVal) { return DM_FALSE; }
  if (CFGetTypeID(pVal) == CFStringGetTypeID())
  {
    bOk = CFStringGetCString((CFStringRef)pVal, pcOut, (CFIndex)uCap, kCFStringEncodingUTF8) ? DM_TRUE : DM_FALSE;
  }
  CFRelease(pVal);
  return bOk;
}

static void af__mac_probe_if_meta(dm_in const char *pcBsd, dm_in int iIoctlFd,
                                  dm_out bool_t *pbWifi, dm_out char *pcDesc, dm_in size_t uDescCap)
{
  CFMutableDictionaryRef pMatch = NULL;
  io_service_t uSvc = IO_OBJECT_NULL;
  struct ifmediareq stIfm;

  *pbWifi = DM_FALSE;
  pcDesc[0] = '\0';
  if (iIoctlFd >= 0)
  {
    memset(&stIfm, 0, sizeof(stIfm));
    snprintf(stIfm.ifm_name, sizeof(stIfm.ifm_name), "%s", pcBsd);
    if ((0 == ioctl(iIoctlFd, SIOCGIFMEDIA, &stIfm)) && (IFM_IEEE80211 == IFM_TYPE(stIfm.ifm_active)))
    {
      *pbWifi = DM_TRUE;
      snprintf(pcDesc, uDescCap, "Wi-Fi");
      return;
    }
  }
  pMatch = IOBSDNameMatching(0, 0, pcBsd);
  if (NULL == pMatch) { return; }
  uSvc = IOServiceGetMatchingService(0, pMatch);
  if (IO_OBJECT_NULL == uSvc) { return; }
  if (IOObjectConformsTo(uSvc, "IO80211Interface"))
  {
    *pbWifi = DM_TRUE;
    snprintf(pcDesc, uDescCap, "Wi-Fi");
  }
  else if (!af__mac_copy_iokit_str(uSvc, CFSTR("USB Product Name"), pcDesc, uDescCap) &&
           !af__mac_copy_iokit_str(uSvc, CFSTR("IOModel"), pcDesc, uDescCap))
  {
    (void)af__mac_copy_iokit_str(uSvc, CFSTR("Product Name"), pcDesc, uDescCap);
  }
  IOObjectRelease(uSvc);
}

static bool_t af__mac_format_sa(dm_in const struct sockaddr *pstSa, dm_out char *pcIp,
                                dm_in size_t uCap, dm_out bool_t *pbV6, dm_out bool_t *pbLl)
{
  *pbV6 = DM_FALSE;
  *pbLl = DM_FALSE;
  if (AF_INET == pstSa->sa_family)
  {
    const struct sockaddr_in *pstIn = (const struct sockaddr_in *)(const void *)pstSa;
    uint32 u32Ip = ntohl(pstIn->sin_addr.s_addr);
    if ((0u == u32Ip) || (127u == (u32Ip >> 24)) ||
        (NULL == inet_ntop(AF_INET, &pstIn->sin_addr, pcIp, (socklen_t)uCap))) { return DM_FALSE; }
    *pbLl = (0xA9FE0000u == (u32Ip & 0xFFFF0000u)) ? DM_TRUE : DM_FALSE;
    return DM_TRUE;
  }
  if (AF_INET6 == pstSa->sa_family)
  {
    const struct sockaddr_in6 *pstIn6 = (const struct sockaddr_in6 *)(const void *)pstSa;
    struct in6_addr stV6 = pstIn6->sin6_addr;
    if (IN6_IS_ADDR_LOOPBACK(&stV6) || IN6_IS_ADDR_MULTICAST(&stV6) ||
        IN6_IS_ADDR_UNSPECIFIED(&stV6)) { return DM_FALSE; }
    *pbLl = IN6_IS_ADDR_LINKLOCAL(&stV6) ? DM_TRUE : DM_FALSE;
    if (*pbLl) { stV6.s6_addr[2] = 0u; stV6.s6_addr[3] = 0u; }
    if (NULL == inet_ntop(AF_INET6, &stV6, pcIp, (socklen_t)uCap)) { return DM_FALSE; }
    *pbV6 = DM_TRUE;
    return DM_TRUE;
  }
  return DM_FALSE;
}

static void af__mac_upsert(dm_io af_wired_addr_st *pastBuf, dm_io uint32 *pu32Cnt,
                           dm_in const af_wired_addr_st *pstItem)
{
  uint32 i = 0u;
  for (i = 0u; i < *pu32Cnt; i++)
  {
    if (0 == strcmp(pastBuf[i].acIp, pstItem->acIp))
    {
      if (pstItem->u32Rank < pastBuf[i].u32Rank) { pastBuf[i] = *pstItem; }
      return;
    }
  }
  if (*pu32Cnt < AF_MAC_USB_TMP_MAX) { pastBuf[*pu32Cnt] = *pstItem; (*pu32Cnt)++; }
}

uint32 af_plat_wired_addrs(dm_out af_wired_addr_st *pastOut, dm_in uint32 u32Cap)
{
  struct ifaddrs *pstList = NULL;
  const struct ifaddrs *pstIt = NULL;
  af_wired_addr_st astTmp[AF_MAC_USB_TMP_MAX];
  uint32 u32Found = 0u;
  uint32 u32Copy = 0u;
  int iFd = -1;

  if ((NULL == pastOut) || (0u == u32Cap) || (0 != getifaddrs(&pstList)) || (NULL == pstList)) { return 0u; }
  iFd = socket(AF_INET, SOCK_DGRAM, 0);
  for (pstIt = pstList; NULL != pstIt; pstIt = pstIt->ifa_next)
  {
    af_wired_if_desc_st stDesc;
    af_wired_addr_st stItem;
    char acIp[AF_WIRED_IP_LEN];
    char acDesc[128];
    bool_t bWifi = DM_FALSE;
    bool_t bV6 = DM_FALSE;
    bool_t bLl = DM_FALSE;
    uint32 u32Rank = UINT32_MAX;
    af_wired_kind_et eKind = AF_WIRED_KIND_NONE;
    unsigned int uFl = pstIt->ifa_flags;

    if ((NULL == pstIt->ifa_name) || (NULL == pstIt->ifa_addr) ||
        ((uFl & (IFF_UP | IFF_RUNNING)) != (IFF_UP | IFF_RUNNING)) ||
        (0u != (uFl & IFF_LOOPBACK))) { continue; }
    if (!af__mac_format_sa(pstIt->ifa_addr, acIp, sizeof(acIp), &bV6, &bLl)) { continue; }
    af__mac_probe_if_meta(pstIt->ifa_name, iFd, &bWifi, acDesc, sizeof(acDesc));
    memset(&stDesc, 0, sizeof(stDesc));
    stDesc.pcName = pstIt->ifa_name; stDesc.pcDesc = acDesc; stDesc.pcIp = acIp;
    stDesc.bUp = DM_TRUE; stDesc.bWifi = bWifi; stDesc.bIpv6 = bV6; stDesc.bLinkLocal = bLl;
    eKind = af_plat_wired_classify(&stDesc, &u32Rank);
    if (AF_WIRED_KIND_NONE == eKind) { continue; }
    memset(&stItem, 0, sizeof(stItem));
    snprintf(stItem.acIp, sizeof(stItem.acIp), "%s", acIp);
    snprintf(stItem.acIfName, sizeof(stItem.acIfName), "%s", pstIt->ifa_name);
    stItem.u32Rank = u32Rank; stItem.eKind = eKind; stItem.bIpv6 = bV6; stItem.bLinkLocal = bLl;
    af__mac_upsert(astTmp, &u32Found, &stItem);
  }
  if (iFd >= 0) { close(iFd); }
  freeifaddrs(pstList);
  af_plat_wired_sort(astTmp, u32Found);
  u32Copy = (u32Found < u32Cap) ? u32Found : u32Cap;
  if (u32Copy > 0u) { memcpy(pastOut, astTmp, (size_t)u32Copy * sizeof(af_wired_addr_st)); }
  return u32Copy;
}
