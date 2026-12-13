/**
 ******************************************************************************
 * @file    af_win_usb.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AF-021 Windows 有线直连网卡枚举与排序（GetAdaptersAddresses 零驱动实现）。
 ******************************************************************************
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>

#include <dm.h>
#include <dm/mem.h>
#include "plat/af_plat_usb.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#define AF_WIN_USB_INIT_BUF 16384u
#define AF_WIN_USB_MAX_BUF  (1024u * 1024u)
#define AF_WIN_USB_TMP_MAX  (AF_WIRED_ADDR_MAX * 2u)

static bool_t af__contains_ci(dm_in const char *pcHay, dm_in const char *pcNeed)
{
  size_t uNeedLen = 0u;
  size_t i = 0u;

  if ((NULL == pcHay) || (NULL == pcNeed) || ('\0' == pcNeed[0])) { return DM_FALSE; }
  uNeedLen = strlen(pcNeed);
  for (; '\0' != *pcHay; pcHay++)
  {
    for (i = 0u; i < uNeedLen; i++)
    {
      unsigned char ucA = (unsigned char)pcHay[i];
      unsigned char ucB = (unsigned char)pcNeed[i];
      if (('\0' == ucA) || (tolower(ucA) != tolower(ucB))) { break; }
    }
    if (i == uNeedLen) { return DM_TRUE; }
  }
  return DM_FALSE;
}

static bool_t af__starts_ci(dm_in const char *pcStr, dm_in const char *pcPrefix)
{
  size_t i = 0u;

  if ((NULL == pcStr) || (NULL == pcPrefix) || ('\0' == pcPrefix[0])) { return DM_FALSE; }
  for (i = 0u; '\0' != pcPrefix[i]; i++)
  {
    unsigned char ucA = (unsigned char)pcStr[i];
    unsigned char ucB = (unsigned char)pcPrefix[i];
    if (('\0' == ucA) || (tolower(ucA) != tolower(ucB))) { return DM_FALSE; }
  }
  return DM_TRUE;
}

static bool_t af__has_any_kw(dm_in const char *pcA, dm_in const char *pcB,
                             dm_in const char *const *ppcKws, dm_in size_t uCnt)
{
  size_t i = 0u;
  for (i = 0u; i < uCnt; i++)
  {
    if (af__contains_ci(pcA, ppcKws[i]) || af__contains_ci(pcB, ppcKws[i])) { return DM_TRUE; }
  }
  return DM_FALSE;
}

static bool_t af__is_excluded_adapter(dm_in const af_wired_if_desc_st *pstDesc)
{
  static const char *const k_apcBadKws[] = {
      "wi-fi", "wifi", "wireless", "wlan", "802.11", "airdrop", "awdl", "llw",
      "virtual", "vmware", "vbox", "hyper-v", "vethernet", "wsl", "loopback",
      "teredo", "isatap", "tap-", "wintun", "wireguard", "tailscale", "zerotier",
      "openvpn", "clash", "mihomo", "utun", "ipsec", "docker", "npcap", "bluetooth",
      "personal area network", "pdp_ip",
  };
  uint32 u32T = pstDesc->u32IfType;

  if ((!pstDesc->bUp) || pstDesc->bLoopback || pstDesc->bWifi || pstDesc->bVirtual) { return DM_TRUE; }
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
  return af__has_any_kw(pstDesc->pcName, pstDesc->pcDesc, k_apcBadKws, ARRAY_SIZE(k_apcBadKws));
}

af_wired_kind_et af_plat_wired_classify(dm_in const af_wired_if_desc_st *pstDesc,
                                        dm_out uint32 *pu32Rank)
{
  static const char *const k_apcUsbKws[] = {
      "apple mobile device ethernet", "apple usb", "ipad", "usbncm", "usb ncm", "cdc ncm",
      "rndis", "remote ndis", "usb-c", "usbc", "usb ethernet", "usb gigabit",
      "usb 10/100", "usb lan", "ax88179", "rtl8153", "rtl8156",
  };
  static const char *const k_apcTbKws[] = {"thunderbolt", "usb4"};
  uint32 u32Rank = UINT32_MAX;
  uint32 u32Off = 0u;
  af_wired_kind_et eKind = AF_WIRED_KIND_NONE;

  if (NULL != pu32Rank) { *pu32Rank = UINT32_MAX; }
  if ((NULL == pstDesc) || af__is_excluded_adapter(pstDesc)) { return AF_WIRED_KIND_NONE; }
  if (pstDesc->bIpv6) { u32Off += 5u; }
  if (pstDesc->bLinkLocal) { u32Off += pstDesc->bIpv6 ? 3u : 2u; }

  if (af__starts_ci(pstDesc->pcName, "anpi") || af__starts_ci(pstDesc->pcName, "usb") ||
      af__has_any_kw(pstDesc->pcName, pstDesc->pcDesc, k_apcUsbKws, ARRAY_SIZE(k_apcUsbKws)))
  {
    eKind = AF_WIRED_KIND_USB_NCM;
    u32Rank = 10u + u32Off;
  }
  else if (af__starts_ci(pstDesc->pcName, "bridge") ||
           af__has_any_kw(pstDesc->pcName, pstDesc->pcDesc, k_apcTbKws, ARRAY_SIZE(k_apcTbKws)))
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
      const af_wired_addr_st *pstPrev = &pastAddrs[j - 1u];
      bool_t bSwap = (pstPrev->u32Rank > stKey.u32Rank) ||
                     ((pstPrev->u32Rank == stKey.u32Rank) && (strcmp(pstPrev->acIp, stKey.acIp) > 0));
      if (!bSwap) { break; }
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

static void af__wide_to_utf8_safe(dm_in const wchar_t *pwcSrc, dm_out char *pcDst, dm_in size_t uCap)
{
  int iN = 0;

  if ((NULL == pcDst) || (0u == uCap)) { return; }
  pcDst[0] = '\0';
  if ((NULL == pwcSrc) || (L'\0' == pwcSrc[0])) { return; }
  iN = WideCharToMultiByte(CP_UTF8, 0u, pwcSrc, -1, pcDst, (int)uCap, NULL, NULL);
  if (iN <= 0) { pcDst[0] = '\0'; }
  pcDst[uCap - 1u] = '\0';
}

static void af__upsert_candidate(dm_io af_wired_addr_st *pastBuf, dm_io uint32 *pu32Cnt,
                                 dm_in uint32 u32Cap, dm_in const af_wired_addr_st *pstItem)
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
  if (*pu32Cnt < u32Cap)
  {
    pastBuf[*pu32Cnt] = *pstItem;
    (*pu32Cnt)++;
  }
}

static bool_t af__format_sockaddr(dm_in const SOCKADDR *pstSa, dm_out char *pcIp, dm_in size_t uCap,
                                  dm_out bool_t *pbIpv6, dm_out bool_t *pbLinkLocal,
                                  dm_out bool_t *pbLoopback)
{
  *pbIpv6 = DM_FALSE;
  *pbLinkLocal = DM_FALSE;
  *pbLoopback = DM_FALSE;
  if (NULL == pstSa) { return DM_FALSE; }
  if (AF_INET == pstSa->sa_family)
  {
    const SOCKADDR_IN *pstIn = (const SOCKADDR_IN *)(const void *)pstSa;
    uint32 u32Ip = ntohl(pstIn->sin_addr.s_addr);
    if ((0u == u32Ip) || (NULL == inet_ntop(AF_INET, &pstIn->sin_addr, pcIp, uCap))) { return DM_FALSE; }
    *pbLoopback = (127u == (u32Ip >> 24)) ? DM_TRUE : DM_FALSE;
    *pbLinkLocal = (0xA9FE0000u == (u32Ip & 0xFFFF0000u)) ? DM_TRUE : DM_FALSE;
    return DM_TRUE;
  }
  if (AF_INET6 == pstSa->sa_family)
  {
    const SOCKADDR_IN6 *pstIn6 = (const SOCKADDR_IN6 *)(const void *)pstSa;
    if (IN6_IS_ADDR_MULTICAST(&pstIn6->sin6_addr) || IN6_IS_ADDR_UNSPECIFIED(&pstIn6->sin6_addr)) { return DM_FALSE; }
    if (NULL == inet_ntop(AF_INET6, &pstIn6->sin6_addr, pcIp, uCap)) { return DM_FALSE; }
    *pbIpv6 = DM_TRUE;
    *pbLoopback = IN6_IS_ADDR_LOOPBACK(&pstIn6->sin6_addr) ? DM_TRUE : DM_FALSE;
    *pbLinkLocal = IN6_IS_ADDR_LINKLOCAL(&pstIn6->sin6_addr) ? DM_TRUE : DM_FALSE;
    return DM_TRUE;
  }
  return DM_FALSE;
}

static void af__collect_adapter(dm_in const IP_ADAPTER_ADDRESSES *pstAd,
                                dm_io af_wired_addr_st *pastTmp, dm_io uint32 *pu32Cnt)
{
  char acName[AF_WIRED_IF_LEN];
  char acDesc[128];
  const IP_ADAPTER_UNICAST_ADDRESS *pstUni = NULL;

  if (IfOperStatusUp != pstAd->OperStatus) { return; }
  af__wide_to_utf8_safe(pstAd->FriendlyName, acName, sizeof(acName));
  af__wide_to_utf8_safe(pstAd->Description, acDesc, sizeof(acDesc));

  for (pstUni = pstAd->FirstUnicastAddress; NULL != pstUni; pstUni = pstUni->Next)
  {
    af_wired_if_desc_st stDesc;
    af_wired_addr_st stItem;
    char acIp[AF_WIRED_IP_LEN];
    uint32 u32Rank = UINT32_MAX;
    af_wired_kind_et eKind = AF_WIRED_KIND_NONE;
    bool_t bIpv6 = DM_FALSE;
    bool_t bLl = DM_FALSE;
    bool_t bLoop = DM_FALSE;

    if ((IpDadStateInvalid == pstUni->DadState) || (IpDadStateDuplicate == pstUni->DadState) ||
        (IpDadStateTentative == pstUni->DadState))
    {
      continue;
    }
    if (!af__format_sockaddr(pstUni->Address.lpSockaddr, acIp, sizeof(acIp), &bIpv6, &bLl, &bLoop))
    {
      continue;
    }
    memset(&stDesc, 0, sizeof(stDesc));
    stDesc.pcName = acName;
    stDesc.pcDesc = acDesc;
    stDesc.pcIp = acIp;
    stDesc.u32IfType = (uint32)pstAd->IfType;
    stDesc.bUp = DM_TRUE;
    stDesc.bLoopback = bLoop;
    stDesc.bWifi = (IF_TYPE_IEEE80211 == pstAd->IfType) ? DM_TRUE : DM_FALSE;
    stDesc.bIpv6 = bIpv6;
    stDesc.bLinkLocal = bLl;
    eKind = af_plat_wired_classify(&stDesc, &u32Rank);
    if (AF_WIRED_KIND_NONE == eKind) { continue; }
    memset(&stItem, 0, sizeof(stItem));
    snprintf(stItem.acIp, sizeof(stItem.acIp), "%s", acIp);
    snprintf(stItem.acIfName, sizeof(stItem.acIfName), "%s", ('\0' != acName[0]) ? acName : acDesc);
    stItem.u32Rank = u32Rank;
    stItem.eKind = eKind;
    stItem.bIpv6 = bIpv6;
    stItem.bLinkLocal = bLl;
    af__upsert_candidate(pastTmp, pu32Cnt, AF_WIN_USB_TMP_MAX, &stItem);
  }
}

uint32 af_plat_wired_addrs(dm_out af_wired_addr_st *pastOut, dm_in uint32 u32Cap)
{
  ULONG ulFlags = GAA_FLAG_INCLUDE_PREFIX | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                  GAA_FLAG_SKIP_DNS_SERVER;
  ULONG ulLen = AF_WIN_USB_INIT_BUF;
  PIP_ADAPTER_ADDRESSES pstBuf = NULL;
  ULONG ulRet = ERROR_BUFFER_OVERFLOW;
  uint32 u32Try = 0u;
  af_wired_addr_st astTmp[AF_WIN_USB_TMP_MAX];
  uint32 u32Found = 0u;
  uint32 u32Copy = 0u;

  if ((NULL == pastOut) || (0u == u32Cap)) { return 0u; }
  for (u32Try = 0u; u32Try < 3u; u32Try++)
  {
    pstBuf = (PIP_ADAPTER_ADDRESSES)dm_malloc_tag((size_t)ulLen, DM_MEM_TAG_SOCK);
    if (NULL == pstBuf) { return 0u; }
    ulRet = GetAdaptersAddresses(AF_UNSPEC, ulFlags, NULL, pstBuf, &ulLen);
    if (ERROR_BUFFER_OVERFLOW != ulRet) { break; }
    dm_free_tag(pstBuf);
    pstBuf = NULL;
    if ((0u == ulLen) || (ulLen > AF_WIN_USB_MAX_BUF)) { return 0u; }
  }
  if ((ERROR_SUCCESS != ulRet) || (NULL == pstBuf))
  {
    if (NULL != pstBuf) { dm_free_tag(pstBuf); }
    return 0u;
  }
  for (const IP_ADAPTER_ADDRESSES *pstAd = pstBuf; NULL != pstAd; pstAd = pstAd->Next)
  {
    af__collect_adapter(pstAd, astTmp, &u32Found);
  }
  dm_free_tag(pstBuf);
  af_plat_wired_sort(astTmp, u32Found);
  u32Copy = (u32Found < u32Cap) ? u32Found : u32Cap;
  if (u32Copy > 0u) { memcpy(pastOut, astTmp, (size_t)u32Copy * sizeof(af_wired_addr_st)); }
  return u32Copy;
}
