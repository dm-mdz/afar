/**
 * @file    af_rt_win.c
 * @brief   af_rt Windows 平台原语：私有目录/文件 DACL、调试输出与本机网络接口自环判定。
 *          SPDX-License-Identifier: Apache-2.0
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <aclapi.h>
#include <iphlpapi.h>
#include <sddl.h>

#include "base/af_rt.h"
#include <dm/fs_util.h>
#include <dm/mem.h>

#include <stdio.h>
#include <string.h>
#include <wchar.h>

#define AF_RT_WIN_PATH_MAX      1024u
#define AF_RT_LOCAL_IP_CAND_MAX 32u

typedef struct af__rt_ip_key {
  bool_t bValid;
  bool_t bV6;
  uint8 au8Bytes[16];
} af__rt_ip_key_st;

/* ---- 1. Windows 私有目录与原子写入（保留 LocalSystem / 交互用户权限） ---- */

static bool_t af__rt_win_is_local_system(void) {
  HANDLE hTok = NULL;
  _Alignas(8) uint8 au8Buf[256];
  DWORD dwSz = 0u;
  bool_t bSys = DM_FALSE;

  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hTok) || (NULL == hTok)) {
    return DM_FALSE;
  }
  if (GetTokenInformation(hTok, TokenUser, au8Buf, (DWORD)sizeof(au8Buf), &dwSz)) {
    const TOKEN_USER *pstUsr = (const TOKEN_USER *)(const void *)au8Buf;
    if ((NULL != pstUsr->User.Sid) && IsWellKnownSid(pstUsr->User.Sid, WinLocalSystemSid)) {
      bSys = DM_TRUE;
    }
  }
  (void)CloseHandle(hTok);
  return bSys;
}

static bool_t af__rt_win_enable_priv(dm_in const wchar_t *pwcPriv) {
  HANDLE hTok = NULL;
  TOKEN_PRIVILEGES stTp;
  BOOL bOk = FALSE;

  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &hTok) ||
      (NULL == hTok)) {
    return DM_FALSE;
  }
  memset(&stTp, 0, sizeof(stTp));
  if (LookupPrivilegeValueW(NULL, pwcPriv, &stTp.Privileges[0].Luid)) {
    stTp.PrivilegeCount = 1u;
    stTp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    bOk = AdjustTokenPrivileges(hTok, FALSE, &stTp, (DWORD)sizeof(stTp), NULL, NULL);
    if (bOk && (ERROR_NOT_ALL_ASSIGNED == GetLastError())) { bOk = FALSE; }
  }
  (void)CloseHandle(hTok);
  return bOk ? DM_TRUE : DM_FALSE;
}

static bool_t af__rt_win_sid_to_str(dm_in PSID pSid, dm_out wchar_t *pwcOut, dm_in size_t uCap) {
  LPWSTR pwcSid = NULL;
  int iN = 0;

  if ((NULL == pSid) || (NULL == pwcOut) || (0u == uCap)) { return DM_FALSE; }
  pwcOut[0] = L'\0';
  if (!ConvertSidToStringSidW(pSid, &pwcSid) || (NULL == pwcSid)) { return DM_FALSE; }
  iN = _snwprintf(pwcOut, uCap, L"%ls", pwcSid);
  LocalFree(pwcSid);
  pwcOut[uCap - 1u] = L'\0';
  return ((iN > 0) && ((size_t)iN < uCap) && (L'\0' != pwcOut[0])) ? DM_TRUE : DM_FALSE;
}

static bool_t af__rt_win_cur_user_sid_str(dm_out wchar_t *pwcOut, dm_in size_t uCap) {
  HANDLE hTok = NULL;
  _Alignas(8) uint8 au8Buf[256];
  DWORD dwSz = 0u;
  bool_t bOk = DM_FALSE;

  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hTok) || (NULL == hTok)) {
    return DM_FALSE;
  }
  if (GetTokenInformation(hTok, TokenUser, au8Buf, (DWORD)sizeof(au8Buf), &dwSz)) {
    const TOKEN_USER *pstUsr = (const TOKEN_USER *)(const void *)au8Buf;
    bOk = af__rt_win_sid_to_str(pstUsr->User.Sid, pwcOut, uCap);
  }
  (void)CloseHandle(hTok);
  return bOk;
}

static bool_t af__rt_win_path_owner_sid_str(dm_in const wchar_t *pwcPath, dm_out wchar_t *pwcOut,
                                            dm_in size_t uCap) {
  PSID pOwner = NULL;
  PSECURITY_DESCRIPTOR pSd = NULL;
  DWORD dwRc = ERROR_SUCCESS;
  bool_t bOk = DM_FALSE;

  if ((NULL == pwcPath) || (L'\0' == pwcPath[0]) || (NULL == pwcOut) || (0u == uCap)) {
    return DM_FALSE;
  }
  pwcOut[0] = L'\0';
  dwRc = GetNamedSecurityInfoW(pwcPath, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION,
                               &pOwner, NULL, NULL, NULL, &pSd);
  if ((ERROR_ACCESS_DENIED == dwRc) && af__rt_win_is_local_system()) {
    HANDLE hObj = INVALID_HANDLE_VALUE;
    (void)af__rt_win_enable_priv(L"SeBackupPrivilege");
    hObj = CreateFileW(pwcPath, READ_CONTROL,
                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                       OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (INVALID_HANDLE_VALUE != hObj) {
      dwRc = GetSecurityInfo(hObj, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION,
                             &pOwner, NULL, NULL, NULL, &pSd);
      (void)CloseHandle(hObj);
    }
  }
  if ((ERROR_SUCCESS == dwRc) && (NULL != pOwner) &&
      !IsWellKnownSid(pOwner, WinLocalSystemSid) &&
      !IsWellKnownSid(pOwner, WinBuiltinAdministratorsSid)) {
    bOk = af__rt_win_sid_to_str(pOwner, pwcOut, uCap);
  }
  if (NULL != pSd) { LocalFree(pSd); }
  return bOk;
}

static bool_t af__rt_win_sddl_to_sd(dm_in const wchar_t *pwcSddl,
                                    dm_out PSECURITY_DESCRIPTOR *ppSd) {
  if ((NULL == pwcSddl) || (NULL == ppSd)) { return DM_FALSE; }
  *ppSd = NULL;
  return (ConvertStringSecurityDescriptorToSecurityDescriptorW(pwcSddl, SDDL_REVISION_1, ppSd,
                                                               NULL) &&
          (NULL != *ppSd))
             ? DM_TRUE
             : DM_FALSE;
}

static bool_t af__rt_win_build_sys_sd(dm_in const wchar_t *pwcPath,
                                      dm_in const wchar_t *pwcOwnerHintPath, dm_in bool_t bDir,
                                      dm_out PSECURITY_DESCRIPTOR *ppSd) {
  wchar_t awcSid[128];
  wchar_t awcSddl[320];
  const wchar_t *pwcWithUsr = bDir ? L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;%ls)"
                                   : L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;%ls)";
  const wchar_t *pwcBase = bDir ? L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)"
                                : L"D:P(A;;FA;;;SY)(A;;FA;;;BA)";
  bool_t bHasOwner = af__rt_win_path_owner_sid_str(pwcPath, awcSid,
                                                   sizeof(awcSid) / sizeof(awcSid[0]));

  if (!bHasOwner && (NULL != pwcOwnerHintPath)) {
    bHasOwner = af__rt_win_path_owner_sid_str(pwcOwnerHintPath, awcSid,
                                              sizeof(awcSid) / sizeof(awcSid[0]));
  }
  if (bHasOwner) {
    int iN = _snwprintf(awcSddl, sizeof(awcSddl) / sizeof(awcSddl[0]), pwcWithUsr, awcSid);
    if ((iN > 0) && ((size_t)iN < (sizeof(awcSddl) / sizeof(awcSddl[0]))) &&
        af__rt_win_sddl_to_sd(awcSddl, ppSd)) {
      return DM_TRUE;
    }
  }
  return af__rt_win_sddl_to_sd(pwcBase, ppSd);
}

static bool_t af__rt_win_build_user_sd(dm_in bool_t bDir, dm_out PSECURITY_DESCRIPTOR *ppSd) {
  wchar_t awcSid[128];
  wchar_t awcSddl[320];
  const wchar_t *pwcFmt = bDir ? L"D:P(A;OICI;FA;;;%ls)(A;OICI;FA;;;SY)"
                               : L"D:P(A;;FA;;;%ls)(A;;FA;;;SY)";
  const wchar_t *pwcFb = bDir ? L"D:P(A;OICI;FA;;;OW)(A;OICI;FA;;;SY)"
                              : L"D:P(A;;FA;;;OW)(A;;FA;;;SY)";

  if (af__rt_win_cur_user_sid_str(awcSid, sizeof(awcSid) / sizeof(awcSid[0]))) {
    int iN = _snwprintf(awcSddl, sizeof(awcSddl) / sizeof(awcSddl[0]), pwcFmt, awcSid);
    if ((iN > 0) && ((size_t)iN < (sizeof(awcSddl) / sizeof(awcSddl[0]))) &&
        af__rt_win_sddl_to_sd(awcSddl, ppSd)) {
      return DM_TRUE;
    }
  }
  return af__rt_win_sddl_to_sd(pwcFb, ppSd);
}

static void af__rt_win_apply_private_sd(dm_in const wchar_t *pwcPath,
                                        dm_in const wchar_t *pwcOwnerHintPath, dm_in bool_t bDir) {
  PSECURITY_DESCRIPTOR pSd = NULL;
  bool_t bSys = af__rt_win_is_local_system();
  bool_t bBuilt = DM_FALSE;

  if ((NULL == pwcPath) || (L'\0' == pwcPath[0])) { return; }
  bBuilt = bSys ? af__rt_win_build_sys_sd(pwcPath, pwcOwnerHintPath, bDir, &pSd)
                : af__rt_win_build_user_sd(bDir, &pSd);
  if (!bBuilt || (NULL == pSd)) { return; }

  if (!SetFileSecurityW(pwcPath, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                        pSd)) {
    if ((ERROR_ACCESS_DENIED == GetLastError()) && bSys) {
      HANDLE hObj = INVALID_HANDLE_VALUE;
      (void)af__rt_win_enable_priv(L"SeRestorePrivilege");
      hObj = CreateFileW(pwcPath, WRITE_DAC,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                         OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
      if (INVALID_HANDLE_VALUE != hObj) {
        (void)SetKernelObjectSecurity(
            hObj, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, pSd);
        (void)CloseHandle(hObj);
      }
    }
  }
  LocalFree(pSd);
}

static int af__rt_win_utf8_to_wide(dm_in const char *pcUtf8, dm_out wchar_t *pwcOut,
                                   dm_in size_t uCap) {
  int iNeed = 0;

  if ((NULL == pcUtf8) || ('\0' == pcUtf8[0]) || (NULL == pwcOut) || (0u == uCap)) {
    return DM_INVALID;
  }
  iNeed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, pcUtf8, -1, pwcOut, (int)uCap);
  if (iNeed <= 0) {
    return (ERROR_INSUFFICIENT_BUFFER == GetLastError()) ? DM_OVERFLOW : DM_INVALID;
  }
  return DM_SUCCESS;
}

int af_rt_mkdir_private(dm_in const char *pcDir) {
  wchar_t awcDir[AF_RT_WIN_PATH_MAX];
  int iRc = DM_SUCCESS;

  if ((NULL == pcDir) || ('\0' == pcDir[0])) { return DM_INVALID; }
  iRc = af__rt_win_utf8_to_wide(pcDir, awcDir, AF_RT_WIN_PATH_MAX);
  if (DM_SUCCESS != iRc) { return iRc; }
  /* 严禁在 Windows 传 0700 给 dm_fs_mkdir_p：DM 会写入仅含当前单用户 SID 的保护 DACL，
   * 抹掉 NT AUTHORITY\SYSTEM 或交互用户权限并导致 LocalSystem 启动时返回 DM_PERM。 */
  iRc = dm_fs_mkdir_p(pcDir, 0755);
  if (DM_SUCCESS != iRc) { return iRc; }
  af__rt_win_apply_private_sd(awcDir, NULL, DM_TRUE);
  return DM_SUCCESS;
}

int af_rt_write_atomic_private(dm_in const char *pcPath, dm_in const void *pvData,
                               dm_in size_t uLen) {
  wchar_t awcPath[AF_RT_WIN_PATH_MAX];
  wchar_t awcParent[AF_RT_WIN_PATH_MAX];
  wchar_t *pwcSlash = NULL;
  wchar_t *pwcBack = NULL;
  wchar_t *pwcSep = NULL;
  int iRc = DM_SUCCESS;

  if ((NULL == pcPath) || ('\0' == pcPath[0]) || ((uLen > 0u) && (NULL == pvData))) {
    return DM_INVALID;
  }
  iRc = af__rt_win_utf8_to_wide(pcPath, awcPath, AF_RT_WIN_PATH_MAX);
  if (DM_SUCCESS != iRc) { return iRc; }
  iRc = dm_fs_write_atomic(pcPath, pvData, uLen, 0644);
  if (DM_SUCCESS != iRc) { return iRc; }
  wcscpy(awcParent, awcPath);
  pwcSlash = wcsrchr(awcParent, L'/');
  pwcBack = wcsrchr(awcParent, L'\\');
  pwcSep = ((NULL != pwcBack) && ((NULL == pwcSlash) || (pwcBack > pwcSlash))) ? pwcBack : pwcSlash;
  if (NULL != pwcSep) { *pwcSep = L'\0'; }
  af__rt_win_apply_private_sd(awcPath, (NULL != pwcSep) ? awcParent : NULL, DM_FALSE);
  return DM_SUCCESS;
}

void af_rt_debug_output(dm_in const char *pcMsg) {
  if ((NULL != pcMsg) && ('\0' != pcMsg[0])) { OutputDebugStringA(pcMsg); }
}

/* ---- 2. 本机 IP 解析、网卡自环匹配与主机名查询 ---- */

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
  ULONG ulCap = 16384u;
  IP_ADAPTER_ADDRESSES *pstBuf = NULL;
  ULONG ulRes = ERROR_BUFFER_OVERFLOW;
  uint32 u32Try = 0u;
  bool_t bMatch = DM_FALSE;

  for (u32Try = 0u; (u32Try < 3u) && (ERROR_BUFFER_OVERFLOW == ulRes); u32Try++) {
    if (NULL != pstBuf) { dm_free_tag(pstBuf); pstBuf = NULL; }
    pstBuf = (IP_ADAPTER_ADDRESSES *)dm_malloc_tag((size_t)ulCap, AF_TAG_OS);
    if (NULL == pstBuf) { return DM_FALSE; }
    ulRes = GetAdaptersAddresses(
        AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
        NULL, pstBuf, &ulCap);
  }
  if (ERROR_SUCCESS == ulRes) {
    const IP_ADAPTER_ADDRESSES *pstAdp = NULL;
    for (pstAdp = pstBuf; (NULL != pstAdp) && (!bMatch); pstAdp = pstAdp->Next) {
      const IP_ADAPTER_UNICAST_ADDRESS *pstUni = NULL;
      for (pstUni = pstAdp->FirstUnicastAddress; (NULL != pstUni) && (!bMatch); pstUni = pstUni->Next) {
        af__rt_ip_key_st stLoc;
        if ((NULL != pstUni->Address.lpSockaddr) &&
            af__rt_sockaddr_to_key(pstUni->Address.lpSockaddr, &stLoc)) {
          bMatch = af__rt_ip_in_list(&stLoc, pastCand, u32Cnt);
        }
      }
    }
  }
  if (NULL != pstBuf) { dm_free_tag(pstBuf); }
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
  wchar_t awcHost[256];
  DWORD dwLen = 256u;

  if ((NULL == pcOut) || (0u == uCap)) { return DM_FALSE; }
  pcOut[0] = '\0';
  if (!GetComputerNameExW(ComputerNameDnsHostname, awcHost, &dwLen)) { return DM_FALSE; }
  if (WideCharToMultiByte(CP_UTF8, 0u, awcHost, -1, pcOut, (int)uCap, NULL, NULL) <= 0) {
    pcOut[0] = '\0';
    return DM_FALSE;
  }
  return ('\0' != pcOut[0]) ? DM_TRUE : DM_FALSE;
}
