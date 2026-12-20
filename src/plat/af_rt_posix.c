/**
 * @file    af_rt_posix.c
 * @brief   af_rt POSIX 平台原语（macOS / Linux）：私有目录/文件权限与本机网络接口自环判定。
 *          SPDX-License-Identifier: Apache-2.0
 */
#include "base/af_rt.h"
#include <dm/fs_util.h>

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <string.h>
#include <unistd.h>

#define AF_RT_LOCAL_IP_CAND_MAX 32u

typedef struct af__rt_ip_key {
  bool_t bValid;
  bool_t bV6;
  uint8 au8Bytes[16];
} af__rt_ip_key_st;

int af_rt_mkdir_private(dm_in const char *pcDir) {
  if ((NULL == pcDir) || ('\0' == pcDir[0])) { return DM_INVALID; }
  return dm_fs_mkdir_p(pcDir, 0700);
}

int af_rt_write_atomic_private(dm_in const char *pcPath, dm_in const void *pvData,
                               dm_in size_t uLen) {
  if ((NULL == pcPath) || ('\0' == pcPath[0]) || ((uLen > 0u) && (NULL == pvData))) {
    return DM_INVALID;
  }
  return dm_fs_write_atomic(pcPath, pvData, uLen, 0600);
}

void af_rt_debug_output(dm_in const char *pcMsg) {
  (void)pcMsg;
}

static void af__rt_norm_v4_mapped(dm_io af__rt_ip_key_st *pstKey) {
  static const uint8 k_au8Prefix[12] = {0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0xFFu, 0xFFu};

  if ((NULL == pstKey) || (!pstKey->bValid) || (!pstKey->bV6)) { return; }
  if (0 == memcmp(pstKey->au8Bytes, k_au8Prefix, sizeof(k_au8Prefix))) {
    memmove(pstKey->au8Bytes, pstKey->au8Bytes + 12u, 4u);
    memset(pstKey->au8Bytes + 4u, 0, 12u);
    pstKey->bV6 = DM_FALSE;
  }
}

static bool_t af__rt_parse_ip_key(dm_in const char *pcHost, dm_out af__rt_ip_key_st *pstKey) {
  if ((NULL == pcHost) || ('\0' == pcHost[0]) || (NULL == pstKey)) { return DM_FALSE; }
  memset(pstKey, 0, sizeof(*pstKey));
  if (1 == inet_pton(AF_INET, pcHost, pstKey->au8Bytes)) {
    pstKey->bValid = DM_TRUE;
    pstKey->bV6 = DM_FALSE;
    return DM_TRUE;
  }
  if (1 == inet_pton(AF_INET6, pcHost, pstKey->au8Bytes)) {
    pstKey->bValid = DM_TRUE;
    pstKey->bV6 = DM_TRUE;
    af__rt_norm_v4_mapped(pstKey);
    return DM_TRUE;
  }
  return DM_FALSE;
}

static bool_t af__rt_ip_is_loopback(dm_in const af__rt_ip_key_st *pstKey) {
  static const uint8 k_au8V6Lo[16] = {0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 1u};
  static const uint8 k_au8Zero[16] = {0u};

  if ((NULL == pstKey) || (!pstKey->bValid)) { return DM_FALSE; }
  if (!pstKey->bV6) {
    return ((127u == pstKey->au8Bytes[0]) || (0 == memcmp(pstKey->au8Bytes, k_au8Zero, 4u)))
               ? DM_TRUE
               : DM_FALSE;
  }
  return ((0 == memcmp(pstKey->au8Bytes, k_au8V6Lo, 16u)) ||
          (0 == memcmp(pstKey->au8Bytes, k_au8Zero, 16u)))
             ? DM_TRUE
             : DM_FALSE;
}

static bool_t af__rt_sockaddr_to_key(dm_in const struct sockaddr *pstSa,
                                     dm_out af__rt_ip_key_st *pstKey) {
  if ((NULL == pstSa) || (NULL == pstKey)) { return DM_FALSE; }
  memset(pstKey, 0, sizeof(*pstKey));
  if (AF_INET == pstSa->sa_family) {
    const struct sockaddr_in *pstIn4 = (const struct sockaddr_in *)(const void *)pstSa;
    memcpy(pstKey->au8Bytes, &pstIn4->sin_addr, 4u);
    pstKey->bValid = DM_TRUE;
    pstKey->bV6 = DM_FALSE;
    return DM_TRUE;
  }
  if (AF_INET6 == pstSa->sa_family) {
    const struct sockaddr_in6 *pstIn6 = (const struct sockaddr_in6 *)(const void *)pstSa;
    memcpy(pstKey->au8Bytes, &pstIn6->sin6_addr, 16u);
    pstKey->bValid = DM_TRUE;
    pstKey->bV6 = DM_TRUE;
    af__rt_norm_v4_mapped(pstKey);
    return DM_TRUE;
  }
  return DM_FALSE;
}

static bool_t af__rt_ip_in_list(dm_in const af__rt_ip_key_st *pstLoc,
                                dm_in const af__rt_ip_key_st *pastCand, dm_in uint32 u32Cnt) {
  uint32 i = 0u;
  size_t uCmp = 0u;

  if ((NULL == pstLoc) || (!pstLoc->bValid) || (NULL == pastCand)) { return DM_FALSE; }
  uCmp = pstLoc->bV6 ? 16u : 4u;
  for (i = 0u; i < u32Cnt; i++) {
    if (pastCand[i].bValid && (pastCand[i].bV6 == pstLoc->bV6) &&
        (0 == memcmp(pastCand[i].au8Bytes, pstLoc->au8Bytes, uCmp))) {
      return DM_TRUE;
    }
  }
  return DM_FALSE;
}

static bool_t af__rt_match_local_nics(dm_in const af__rt_ip_key_st *pastCand, dm_in uint32 u32Cnt) {
  struct ifaddrs *pstIfa = NULL;
  const struct ifaddrs *pstCur = NULL;
  bool_t bMatch = DM_FALSE;

  if (0 == getifaddrs(&pstIfa)) {
    for (pstCur = pstIfa; (NULL != pstCur) && (!bMatch); pstCur = pstCur->ifa_next) {
      af__rt_ip_key_st stLoc;
      if ((NULL != pstCur->ifa_addr) && af__rt_sockaddr_to_key(pstCur->ifa_addr, &stLoc)) {
        bMatch = af__rt_ip_in_list(&stLoc, pastCand, u32Cnt);
      }
    }
    if (NULL != pstIfa) { freeifaddrs(pstIfa); }
  }
  return bMatch;
}

bool_t af_rt_any_host_is_local(dm_in const char *const *ppcHosts, dm_in uint32 u32Cnt) {
  af__rt_ip_key_st astKeys[AF_RT_LOCAL_IP_CAND_MAX];
  uint32 u32KeyCnt = 0u;
  uint32 i = 0u;

  if ((NULL == ppcHosts) || (0u == u32Cnt)) { return DM_FALSE; }
  for (i = 0u; i < u32Cnt; i++) {
    af__rt_ip_key_st stKey;
    if ((NULL == ppcHosts[i]) || ('\0' == ppcHosts[i][0])) { continue; }
    if (af__rt_parse_ip_key(ppcHosts[i], &stKey)) {
      if (af__rt_ip_is_loopback(&stKey)) { return DM_TRUE; }
      if (u32KeyCnt < AF_RT_LOCAL_IP_CAND_MAX) { astKeys[u32KeyCnt++] = stKey; }
    }
  }
  return (u32KeyCnt > 0u) ? af__rt_match_local_nics(astKeys, u32KeyCnt) : DM_FALSE;
}

bool_t af_rt_local_hostname(dm_out char *pcOut, dm_in size_t uCap) {
  if ((NULL == pcOut) || (0u == uCap)) { return DM_FALSE; }
  pcOut[0] = '\0';
  if (0 != gethostname(pcOut, uCap - 1u)) {
    pcOut[0] = '\0';
    return DM_FALSE;
  }
  pcOut[uCap - 1u] = '\0';
  return ('\0' != pcOut[0]) ? DM_TRUE : DM_FALSE;
}
