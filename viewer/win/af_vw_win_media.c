/**
 * @file    af_vw_win_media.c
 * @brief   Windows 控端 WASAPI 48kHz 播/采与防回环热插拔、CredMan 凭据、电量探针与 WinDNS mDNS 浏览。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "vw_win_med"

#include "af_vw_win_internal.h"

#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <process.h>
#include <propsys.h>
#include <stdio.h>
#include <string.h>
#include <wincred.h>
#include <windns.h>
#include <winsock2.h>
#include <ws2tcpip.h>

#define AF_VW_AUD_RATE       48000u
#define AF_VW_AUD_FRAME_SMPS 960u
#define AF_VW_AUD_BUF_HNS    400000
#define AF_VW_CRED_PREFIX    L"Afar/client/"
#define AF_VW_AUD_FLAGS_CONV (AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY)

static const GUID kAfClsidMmEnum = {0xbcde0395u, 0xe52fu, 0x467cu, {0x8eu, 0x3du, 0xc4u, 0x57u, 0x92u, 0x91u, 0x69u, 0x2eu}};
static const GUID kAfIidMmEnum = {0xa95664d2u, 0x9614u, 0x4f35u, {0xa7u, 0x46u, 0xdeu, 0x8du, 0xb6u, 0x36u, 0x17u, 0xe6u}};
static const GUID kAfIidMmNotify = {0x7991eec9u, 0x7e89u, 0x4d85u, {0x83u, 0x90u, 0x6cu, 0x70u, 0x3cu, 0xecu, 0x60u, 0xc0u}};
static const GUID kAfIidAudCli = {0x1cb9ad4cu, 0xdbfau, 0x4c32u, {0xb1u, 0x78u, 0xc2u, 0xf5u, 0x68u, 0xa7u, 0x03u, 0xb2u}};
static const GUID kAfIidAudRen = {0xf294acfcu, 0x3146u, 0x4483u, {0xa7u, 0xbfu, 0xadu, 0xdcu, 0xa7u, 0xc2u, 0x60u, 0xe2u}};
static const GUID kAfIidAudCap = {0xc8adbd64u, 0xe71eu, 0x48a0u, {0xa4u, 0xdeu, 0x18u, 0x5cu, 0x39u, 0x5cu, 0xd3u, 0x17u}};
static const PROPERTYKEY kAfPkeyDevName = {{0xa45c254eu, 0xdf1cu, 0x4efdu, {0x80u, 0x20u, 0x67u, 0xd1u, 0x46u, 0xa8u, 0x50u, 0xe0u}}, 14u};

typedef struct af__mm_notify { const IMMNotificationClientVtbl *lpVtbl; _Atomic LONG lRef; _Atomic bool_t bClosed; } af__mm_notify_st;

typedef struct af__vw_aud_ctx {
  SRWLOCK stRenLock, stMicLock;
  IMMDeviceEnumerator *pEnum;
  af__mm_notify_st *pstNotify;
  IAudioClient *pRenCli;
  IAudioRenderClient *pRen;
  UINT32 u32RenBufFrames;
  uint32 u32RenFailCnt;
  uint64 u64RenNextTryMs;
  bool_t bRenOpen, bMicOpen, bRenLostNotified;
  HANDLE hMtaThr, hMtaReadyEv, hMtaStopEv;
  HANDLE hMicThr, hMicStopEv;
  _Atomic bool_t bRenReopen, bMicStop, bMicReopen;
} af__vw_aud_ctx_st;

typedef struct af__mdns_ctx {
  CRITICAL_SECTION stMtx;
  _Atomic uint32 u32Ref;
  bool_t bStopped;
  af_cli_mdns_item_st *pastOut;
  uint32 u32Cap, u32Cnt;
} af__mdns_ctx_st;

static af__vw_aud_ctx_st g_stAud = {.stRenLock = SRWLOCK_INIT, .stMicLock = SRWLOCK_INIT};
static bool_t g_bCapsCodecCached = DM_FALSE;
static bool_t g_bCapsCodec444 = DM_FALSE;

static void af__mrel(dm_io void **ppObj) {
  if ((NULL != ppObj) && (NULL != *ppObj)) { IUnknown_Release((IUnknown *)(*ppObj)); *ppObj = NULL; }
}

/* ---- 1. CredMan 密钥环（精确错误码映射，绝不明文落盘） ---- */

int af_vw_win_cred_map_err(dm_in DWORD dwErr) {
  if (ERROR_SUCCESS == dwErr) { return DM_SUCCESS; }
  if (ERROR_NOT_FOUND == dwErr) { return DM_NOT_FOUND; }
  if ((ERROR_NO_SUCH_LOGON_SESSION == dwErr) || (ERROR_NOT_SUPPORTED == dwErr) ||
      (RPC_S_SERVER_UNAVAILABLE == dwErr) || (ERROR_ACCESS_DENIED == dwErr) ||
      (ERROR_INVALID_FLAGS == dwErr) || ((DWORD)0x8010006Eu == dwErr)) {
    return AF_ERR_CLI_KEYRING_UNAVAIL;
  }
  return AF_ERR_CLI_KEYRING_UNAVAIL;
}

static int af__cred_build_target(dm_in const char *pcKey, dm_out wchar_t *pwcOut, dm_in size_t uCap) {
  wchar_t awcKey[192];
  if ((NULL == pcKey) || ('\0' == pcKey[0]) || (NULL == pwcOut) || (uCap < 32u)) { return AF_ERR_CLI_BAD_ARG; }
  if (DM_SUCCESS != af_vw_win_u8_to_w(pcKey, awcKey, 192u)) { return AF_ERR_CLI_BAD_ARG; }
  (void)_snwprintf(pwcOut, uCap, L"%ls%ls", AF_VW_CRED_PREFIX, awcKey);
  pwcOut[uCap - 1u] = L'\0';
  dm_mem_zeroize(awcKey, sizeof(awcKey));
  return DM_SUCCESS;
}

int af_vw_win_secret_set(dm_in const char *pcKey, dm_in const char *pcVal) {
  wchar_t awcTarget[256];
  CREDENTIALW stCred;
  size_t uValLen = 0u;
  int iRc = DM_SUCCESS;
  if ((NULL == pcKey) || (NULL == pcVal) || (DM_SUCCESS != af__cred_build_target(pcKey, awcTarget, 256u))) {
    return AF_ERR_CLI_BAD_ARG;
  }
  uValLen = strlen(pcVal);
  if (uValLen > CRED_MAX_CREDENTIAL_BLOB_SIZE) { dm_mem_zeroize(awcTarget, sizeof(awcTarget)); return AF_ERR_CLI_BAD_ARG; }
  memset(&stCred, 0, sizeof(stCred));
  stCred.Type = CRED_TYPE_GENERIC; stCred.TargetName = awcTarget;
  stCred.CredentialBlobSize = (DWORD)uValLen; stCred.CredentialBlob = (LPBYTE)(uintptr_t)pcVal;
  stCred.Persist = CRED_PERSIST_LOCAL_MACHINE; stCred.UserName = L"AfarClient";
  if (!CredWriteW(&stCred, 0u)) {
    DWORD dwErr = GetLastError();
    iRc = af_vw_win_cred_map_err(dwErr);
    DM_LOG_WARN("CredWriteW failed win32=%lu", (unsigned long)dwErr);
  }
  dm_mem_zeroize(awcTarget, sizeof(awcTarget));
  return iRc;
}

int af_vw_win_secret_get(dm_in const char *pcKey, dm_out char *pcBuf, dm_in size_t uCap) {
  wchar_t awcTarget[256];
  PCREDENTIALW pstCred = NULL;
  int iRc = DM_SUCCESS;
  if ((NULL == pcKey) || (NULL == pcBuf) || (0u == uCap)) { return AF_ERR_CLI_BAD_ARG; }
  pcBuf[0] = '\0';
  if (DM_SUCCESS != af__cred_build_target(pcKey, awcTarget, 256u)) { return AF_ERR_CLI_BAD_ARG; }
  if (!CredReadW(awcTarget, CRED_TYPE_GENERIC, 0u, &pstCred)) {
    DWORD dwErr = GetLastError();
    iRc = af_vw_win_cred_map_err(dwErr);
    if (DM_NOT_FOUND != iRc) { DM_LOG_WARN("CredReadW failed win32=%lu", (unsigned long)dwErr); }
    dm_mem_zeroize(awcTarget, sizeof(awcTarget));
    return iRc;
  }
  if ((NULL != pstCred) && (NULL != pstCred->CredentialBlob)) {
    size_t uCopy = ((size_t)pstCred->CredentialBlobSize < (uCap - 1u)) ? (size_t)pstCred->CredentialBlobSize : (uCap - 1u);
    if (uCopy > 0u) { memcpy(pcBuf, pstCred->CredentialBlob, uCopy); }
    pcBuf[uCopy] = '\0';
    dm_mem_zeroize(pstCred->CredentialBlob, (size_t)pstCred->CredentialBlobSize);
  }
  if (NULL != pstCred) { CredFree(pstCred); }
  dm_mem_zeroize(awcTarget, sizeof(awcTarget));
  return DM_SUCCESS;
}

int af_vw_win_secret_del(dm_in const char *pcKey) {
  wchar_t awcTarget[256];
  int iRc = DM_SUCCESS;
  if (DM_SUCCESS != af__cred_build_target(pcKey, awcTarget, 256u)) { return AF_ERR_CLI_BAD_ARG; }
  if (!CredDeleteW(awcTarget, CRED_TYPE_GENERIC, 0u)) {
    DWORD dwErr = GetLastError();
    iRc = af_vw_win_cred_map_err(dwErr);
    if (DM_NOT_FOUND != iRc) { DM_LOG_WARN("CredDeleteW failed win32=%lu", (unsigned long)dwErr); }
  }
  dm_mem_zeroize(awcTarget, sizeof(awcTarget));
  return iRc;
}

/* ---- 2. 硬件电量探针、WM_POWERBROADCAST 与能力探测 ---- */

void af_vw_win_parse_power_status(dm_in const SYSTEM_POWER_STATUS *pstSt, dm_out bool_t *pbHasBat,
                                  dm_out int32 *pi32Pct, dm_out bool_t *pbChg) {
  bool_t bHas = DM_FALSE;
  if ((NULL == pstSt) || (NULL == pbHasBat) || (NULL == pi32Pct) || (NULL == pbChg)) { return; }
  bHas = (0u == (pstSt->BatteryFlag & 128u)) ? DM_TRUE : DM_FALSE;
  *pbHasBat = bHas;
  *pi32Pct = bHas ? ((pstSt->BatteryLifePercent <= 100u) ? (int32)pstSt->BatteryLifePercent : -1) : -1;
  *pbChg = (bHas && (1u == pstSt->ACLineStatus)) ? DM_TRUE : DM_FALSE;
}

void af_vw_win_on_power_broadcast(dm_in WPARAM wParam) {
  SYSTEM_POWER_STATUS stPwr;
  bool_t bHas = DM_FALSE, bChg = DM_FALSE;
  int32 i32Pct = -1;
  if (PBT_APMSUSPEND == wParam) {
    af_client_on_power_event(DM_TRUE);
    return;
  }
  if (PBT_APMRESUMEAUTOMATIC == wParam) {
    af_client_on_power_event(DM_FALSE);
    return;
  }
  if (PBT_APMPOWERSTATUSCHANGE != wParam) { return; }
  memset(&stPwr, 0, sizeof(stPwr));
  if (GetSystemPowerStatus(&stPwr)) {
    af_vw_win_parse_power_status(&stPwr, &bHas, &i32Pct, &bChg);
    af_client_on_battery_changed(bHas, i32Pct, bChg);
  }
}

static uint16 af__probe_max_fps(void) {
  DWORD dwMaxHz = 0u, dwDev = 0u;
  DISPLAY_DEVICEW stDd;
  DEVMODEW stDm;
  for (dwDev = 0u; dwDev < 32u; dwDev++) {
    memset(&stDd, 0, sizeof(stDd));
    stDd.cb = (DWORD)sizeof(stDd);
    if (!EnumDisplayDevicesW(NULL, dwDev, &stDd, 0u)) { break; }
    if (0u == (stDd.StateFlags & DISPLAY_DEVICE_ACTIVE)) { continue; }
    memset(&stDm, 0, sizeof(stDm));
    stDm.dmSize = (WORD)sizeof(stDm);
    if (EnumDisplaySettingsW(stDd.DeviceName, ENUM_CURRENT_SETTINGS, &stDm) &&
        (0u != (stDm.dmFields & DM_DISPLAYFREQUENCY)) &&
        (stDm.dmDisplayFrequency > dwMaxHz) && (stDm.dmDisplayFrequency < 1000u)) {
      dwMaxHz = stDm.dmDisplayFrequency;
    }
  }
  if (0u == dwMaxHz) {
    memset(&stDm, 0, sizeof(stDm));
    stDm.dmSize = (WORD)sizeof(stDm);
    if (EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &stDm) &&
        (0u != (stDm.dmFields & DM_DISPLAYFREQUENCY))) {
      dwMaxHz = stDm.dmDisplayFrequency;
    }
  }
  return (dwMaxHz >= 110u) ? 120u : 60u;
}

void af_vw_win_probe_caps(dm_out af_cli_caps_st *pstCaps) {
  SYSTEM_POWER_STATUS stPwr;
  if (NULL == pstCaps) { return; }
  (void)snprintf(pstCaps->acPlatform, sizeof(pstCaps->acPlatform), "windows");
  pstCaps->bIsDesktop = DM_TRUE; pstCaps->bSidecar = DM_FALSE; pstCaps->bBtKbd = DM_FALSE;
  (void)snprintf(pstCaps->acEscapeHotkey, sizeof(pstCaps->acEscapeHotkey), "Ctrl+Alt+Shift+Q");
  memset(&stPwr, 0, sizeof(stPwr));
  if (GetSystemPowerStatus(&stPwr)) {
    af_vw_win_parse_power_status(&stPwr, &pstCaps->bHasBattery, &pstCaps->i32BatteryPct, &pstCaps->bBatteryCharging);
  } else {
    pstCaps->bHasBattery = DM_FALSE; pstCaps->i32BatteryPct = -1; pstCaps->bBatteryCharging = DM_FALSE;
  }
  if (!g_bCapsCodecCached) {
    af_vw_codec_probe_st stProbe;
    af_vw_win_gfx_probe(&stProbe);
    g_bCapsCodec444 = stProbe.bHevc444; g_bCapsCodecCached = DM_TRUE;
  }
  pstCaps->bCodec444 = g_bCapsCodec444;
  pstCaps->u16MaxFps = af__probe_max_fps();
}

int af_vw_win_biometric_auth(dm_in const char *pcReason, dm_out char *pcErrCode, dm_in size_t uCap) {
  (void)pcReason;
  if ((NULL != pcErrCode) && (uCap > 0u)) { (void)snprintf(pcErrCode, uCap, "not_available"); }
  return AF_ERR_CLI_UNSUPPORTED;
}

/* ---- 3. WinDNS DnsStartMulticastQuery 浏览 _afar._tcp.local ---- */

static af_cli_mdns_item_st *af__mdns_find_or_add(dm_io af__mdns_ctx_st *pstC, dm_in const char *pcName) {
  uint32 i = 0u;
  for (i = 0u; i < pstC->u32Cnt; i++) {
    if (0 == strcmp(pstC->pastOut[i].acName, pcName)) { return &pstC->pastOut[i]; }
  }
  if (pstC->u32Cnt >= pstC->u32Cap) { return NULL; }
  memset(&pstC->pastOut[pstC->u32Cnt], 0, sizeof(af_cli_mdns_item_st));
  (void)snprintf(pstC->pastOut[pstC->u32Cnt].acName, sizeof(pstC->pastOut[pstC->u32Cnt].acName), "%s", pcName);
  pstC->pastOut[pstC->u32Cnt].u16Port = AF_DEFAULT_PORT;
  return &pstC->pastOut[pstC->u32Cnt++];
}

static void af__mdns_add_addr(dm_io af_cli_mdns_item_st *pstIt, dm_in const char *pcAddr) {
  uint32 i = 0u;
  if ((NULL == pstIt) || (NULL == pcAddr) || ('\0' == pcAddr[0])) { return; }
  for (i = 0u; i < pstIt->u32AddrCnt; i++) {
    if (0 == strcmp(pstIt->aacAddrs[i], pcAddr)) { return; }
  }
  if (pstIt->u32AddrCnt < AF_CLI_MAX_ADDRS) { (void)snprintf(pstIt->aacAddrs[pstIt->u32AddrCnt++], 64u, "%s", pcAddr); }
}

static void af__mdns_parse_txt(dm_io af_cli_mdns_item_st *pstIt, dm_in const DNS_TXT_DATAW *pstTxt) {
  DWORD j = 0u;
  for (j = 0u; j < pstTxt->dwStringCount; j++) {
    char acTmp[128];
    if (DM_SUCCESS != af_vw_win_w_to_u8(pstTxt->pStringArray[j], acTmp, sizeof(acTmp))) { continue; }
    if (0 == strncmp(acTmp, "os=", 3u)) { (void)snprintf(pstIt->acHostOs, sizeof(pstIt->acHostOs), "%s", acTmp + 3u); }
    else if (0 == strncmp(acTmp, "fp=", 3u)) { (void)snprintf(pstIt->acFpHint, sizeof(pstIt->acFpHint), "%s", acTmp + 3u); }
  }
}

static void af__mdns_parse_records(dm_io af__mdns_ctx_st *pstC, dm_in PDNS_RECORDW pstRec) {
  PDNS_RECORDW pstCur = NULL;
  af_cli_mdns_item_st *pstLast = NULL;
  for (pstCur = pstRec; NULL != pstCur; pstCur = pstCur->pNext) {
    char acTmp[128];
    if ((DNS_TYPE_PTR == pstCur->wType) && (NULL != pstCur->Data.PTR.pNameHost)) {
      if (DM_SUCCESS == af_vw_win_w_to_u8(pstCur->Data.PTR.pNameHost, acTmp, sizeof(acTmp))) {
        char *pcDot = strstr(acTmp, "._afar._tcp");
        if (NULL != pcDot) { *pcDot = '\0'; }
        pstLast = af__mdns_find_or_add(pstC, acTmp);
      }
    } else if ((DNS_TYPE_SRV == pstCur->wType) && (NULL != pstLast)) {
      pstLast->u16Port = pstCur->Data.SRV.wPort;
      if (NULL != pstCur->Data.SRV.pNameTarget) {
        (void)af_vw_win_w_to_u8(pstCur->Data.SRV.pNameTarget, pstLast->acHost, sizeof(pstLast->acHost));
      }
    } else if ((DNS_TYPE_A == pstCur->wType) && (NULL != pstLast)) {
      struct in_addr stA; stA.S_un.S_addr = pstCur->Data.A.IpAddress;
      if (NULL != inet_ntop(AF_INET, &stA, acTmp, sizeof(acTmp))) {
        char acHp[80]; (void)snprintf(acHp, sizeof(acHp), "%s:%u", acTmp, (unsigned)pstLast->u16Port);
        af__mdns_add_addr(pstLast, acHp);
      }
    } else if ((DNS_TYPE_TEXT == pstCur->wType) && (NULL != pstLast)) {
      af__mdns_parse_txt(pstLast, &pstCur->Data.TXT);
    }
  }
}

static VOID WINAPI af__mdns_query_cb(PVOID pvCtx, PMDNS_QUERY_HANDLE pstH, PDNS_QUERY_RESULT pstRes) {
  af__mdns_ctx_st *pstC = (af__mdns_ctx_st *)pvCtx;
  (void)pstH;
  if ((NULL != pstC) && (NULL != pstRes) && (NULL != pstRes->pQueryRecords)) {
    EnterCriticalSection(&pstC->stMtx);
    if (!pstC->bStopped) { af__mdns_parse_records(pstC, (PDNS_RECORDW)(void *)pstRes->pQueryRecords); }
    LeaveCriticalSection(&pstC->stMtx);
  }
  if ((NULL != pstRes) && (NULL != pstRes->pQueryRecords)) {
    DnsRecordListFree(pstRes->pQueryRecords, DnsFreeRecordList);
  }
}

int af_vw_win_mdns_browse(dm_in uint32 u32TimeoutMs, dm_out af_cli_mdns_item_st *pastOut,
                          dm_in uint32 u32Cap, dm_out uint32 *pu32Count) {
  af__mdns_ctx_st *pstC = NULL;
  MDNS_QUERY_REQUEST stReq;
  MDNS_QUERY_HANDLE stH;
  DWORD dwWait = (u32TimeoutMs > 0u) ? ((u32TimeoutMs > 5000u) ? 5000u : u32TimeoutMs) : 1500u;
  if ((NULL == pastOut) || (0u == u32Cap) || (NULL == pu32Count)) { return DM_INVALID; }
  *pu32Count = 0u;
  pstC = (af__mdns_ctx_st *)dm_calloc_tag(1u, sizeof(*pstC), AF_TAG_VIEWER_OS);
  if (NULL == pstC) { return DM_ALLOC; }
  InitializeCriticalSection(&pstC->stMtx); atomic_init(&pstC->u32Ref, 1u);
  pstC->pastOut = pastOut; pstC->u32Cap = u32Cap;
  memset(&stReq, 0, sizeof(stReq)); memset(&stH, 0, sizeof(stH));
  stReq.Version = DNS_QUERY_REQUEST_VERSION1; stReq.Query = L"_afar._tcp.local";
  stReq.QueryType = DNS_TYPE_PTR; stReq.QueryOptions = DNS_QUERY_STANDARD;
  stReq.pQueryCallback = af__mdns_query_cb; stReq.pQueryContext = pstC;
  if (ERROR_SUCCESS == DnsStartMulticastQuery(&stReq, &stH)) { Sleep(dwWait); (void)DnsStopMulticastQuery(&stH); }
  EnterCriticalSection(&pstC->stMtx); pstC->bStopped = DM_TRUE; *pu32Count = pstC->u32Cnt; LeaveCriticalSection(&pstC->stMtx);
  DeleteCriticalSection(&pstC->stMtx); dm_free_tag(pstC);
  return DM_SUCCESS;
}

/* ---- 4. WASAPI 48kHz 立体声播放 + 采麦（过滤 Afar/VB-Audio）+ IMMNotificationClient ---- */

static bool_t af__contains_ci(dm_in const char *pcHay, dm_in const char *pcNeed) {
  size_t uH = (NULL != pcHay) ? strlen(pcHay) : 0u, uN = (NULL != pcNeed) ? strlen(pcNeed) : 0u, i = 0u;
  if ((0u == uN) || (uN > uH)) { return DM_FALSE; }
  for (i = 0u; i <= (uH - uN); i++) {
    size_t j = 0u; bool_t bEq = DM_TRUE;
    for (j = 0u; j < uN; j++) {
      char cA = pcHay[i + j], cB = pcNeed[j];
      if ((cA >= 'A') && (cA <= 'Z')) { cA = (char)(cA + ('a' - 'A')); }
      if ((cB >= 'A') && (cB <= 'Z')) { cB = (char)(cB + ('a' - 'A')); }
      if (cA != cB) { bEq = DM_FALSE; break; }
    }
    if (bEq) { return DM_TRUE; }
  }
  return DM_FALSE;
}

bool_t af_vw_win_mic_is_loopback_name(dm_in const char *pcName) {
  if ((NULL == pcName) || ('\0' == pcName[0])) { return DM_FALSE; }
  return (af__contains_ci(pcName, "afar") || af__contains_ci(pcName, "vb-audio")) ? DM_TRUE : DM_FALSE;
}

static HRESULT STDMETHODCALLTYPE af__mm_qi(IMMNotificationClient *pT, REFIID r, void **pp) {
  if (NULL == pp) { return E_POINTER; }
  if (IsEqualIID(r, &IID_IUnknown) || IsEqualIID(r, &kAfIidMmNotify)) { *pp = pT; IMMNotificationClient_AddRef(pT); return S_OK; }
  *pp = NULL; return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE af__mm_addref(IMMNotificationClient *pT) {
  return (ULONG)(atomic_fetch_add(&((af__mm_notify_st *)(void *)pT)->lRef, 1) + 1);
}
static ULONG STDMETHODCALLTYPE af__mm_rel(IMMNotificationClient *pT) {
  af__mm_notify_st *pstN = (af__mm_notify_st *)(void *)pT;
  LONG lRem = atomic_fetch_sub(&pstN->lRef, 1) - 1;
  if (0 == lRem) { dm_free_tag(pstN); }
  return (ULONG)lRem;
}
static HRESULT STDMETHODCALLTYPE af__mm_state(IMMNotificationClient *pT, LPCWSTR pId, DWORD dwSt) {
  af__mm_notify_st *pstN = (af__mm_notify_st *)(void *)pT;
  (void)pId;
  if ((!atomic_load(&pstN->bClosed)) && (DEVICE_STATE_ACTIVE != dwSt)) {
    atomic_store(&g_stAud.bRenReopen, DM_TRUE); atomic_store(&g_stAud.bMicReopen, DM_TRUE);
  }
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE af__mm_noop(IMMNotificationClient *pT, LPCWSTR pId) { (void)pT; (void)pId; return S_OK; }
static HRESULT STDMETHODCALLTYPE af__mm_def(IMMNotificationClient *pT, EDataFlow eF, ERole eR, LPCWSTR pId) {
  af__mm_notify_st *pstN = (af__mm_notify_st *)(void *)pT;
  (void)pId;
  if ((eConsole == eR) && (!atomic_load(&pstN->bClosed))) {
    if (eRender == eF) { atomic_store(&g_stAud.bRenReopen, DM_TRUE); }
    else if (eCapture == eF) { atomic_store(&g_stAud.bMicReopen, DM_TRUE); }
  }
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE af__mm_prop(IMMNotificationClient *pT, LPCWSTR pId, const PROPERTYKEY stK) {
  (void)pT; (void)pId; (void)stK; return S_OK;
}
static const IMMNotificationClientVtbl g_stMmNotVtbl = {
    af__mm_qi, af__mm_addref, af__mm_rel, af__mm_state, af__mm_noop, af__mm_noop, af__mm_def, af__mm_prop};

static void af__fill_pcm_wfx(dm_out WAVEFORMATEX *pstWfx, dm_in uint8 u8Ch) {
  memset(pstWfx, 0, sizeof(*pstWfx));
  pstWfx->wFormatTag = WAVE_FORMAT_PCM; pstWfx->nChannels = (WORD)u8Ch;
  pstWfx->nSamplesPerSec = AF_VW_AUD_RATE; pstWfx->wBitsPerSample = 16u;
  pstWfx->nBlockAlign = (WORD)(u8Ch * 2u); pstWfx->nAvgBytesPerSec = pstWfx->nSamplesPerSec * (DWORD)pstWfx->nBlockAlign;
}

static void af__close_render_locked(void) {
  if (NULL != g_stAud.pRenCli) { (void)IAudioClient_Stop(g_stAud.pRenCli); }
  af__mrel((void **)&g_stAud.pRen); af__mrel((void **)&g_stAud.pRenCli);
  g_stAud.bRenOpen = DM_FALSE; g_stAud.u32RenBufFrames = 0u;
}

static unsigned __stdcall af__mta_anchor_main(void *pvArg) {
  HRESULT hrCo = CoInitializeEx(NULL, COINIT_MULTITHREADED);
  (void)pvArg;
  if (NULL != g_stAud.hMtaReadyEv) { (void)SetEvent(g_stAud.hMtaReadyEv); }
  if (NULL != g_stAud.hMtaStopEv) { (void)WaitForSingleObject(g_stAud.hMtaStopEv, INFINITE); }
  if (SUCCEEDED(hrCo)) { CoUninitialize(); }
  return 0u;
}

static bool_t af__ensure_mta_locked(void) {
  uintptr_t uThr = 0u;
  if (NULL != g_stAud.hMtaThr) { return DM_TRUE; }
  g_stAud.hMtaReadyEv = CreateEventW(NULL, TRUE, FALSE, NULL);
  g_stAud.hMtaStopEv = CreateEventW(NULL, TRUE, FALSE, NULL);
  if ((NULL == g_stAud.hMtaReadyEv) || (NULL == g_stAud.hMtaStopEv)) {
    if (NULL != g_stAud.hMtaReadyEv) { (void)CloseHandle(g_stAud.hMtaReadyEv); g_stAud.hMtaReadyEv = NULL; }
    if (NULL != g_stAud.hMtaStopEv) { (void)CloseHandle(g_stAud.hMtaStopEv); g_stAud.hMtaStopEv = NULL; }
    return DM_FALSE;
  }
  uThr = _beginthreadex(NULL, 0u, af__mta_anchor_main, NULL, 0u, NULL);
  if (0u == uThr) {
    (void)CloseHandle(g_stAud.hMtaReadyEv); g_stAud.hMtaReadyEv = NULL;
    (void)CloseHandle(g_stAud.hMtaStopEv); g_stAud.hMtaStopEv = NULL;
    return DM_FALSE;
  }
  g_stAud.hMtaThr = (HANDLE)uThr;
  (void)WaitForSingleObject(g_stAud.hMtaReadyEv, 2000u);
  return DM_TRUE;
}

static void af__stop_mta_locked(void) {
  if (NULL != g_stAud.hMtaStopEv) { (void)SetEvent(g_stAud.hMtaStopEv); }
  if (NULL != g_stAud.hMtaThr) { (void)WaitForSingleObject(g_stAud.hMtaThr, 2000u); (void)CloseHandle(g_stAud.hMtaThr); g_stAud.hMtaThr = NULL; }
  if (NULL != g_stAud.hMtaReadyEv) { (void)CloseHandle(g_stAud.hMtaReadyEv); g_stAud.hMtaReadyEv = NULL; }
  if (NULL != g_stAud.hMtaStopEv) { (void)CloseHandle(g_stAud.hMtaStopEv); g_stAud.hMtaStopEv = NULL; }
}

static void af__ensure_notify_locked(void) {
  if (NULL != g_stAud.pEnum) { return; }
  if (SUCCEEDED(CoCreateInstance(&kAfClsidMmEnum, NULL, CLSCTX_ALL, &kAfIidMmEnum, (void **)&g_stAud.pEnum)) &&
      (NULL != g_stAud.pEnum)) {
    g_stAud.pstNotify = (af__mm_notify_st *)dm_calloc_tag(1u, sizeof(*g_stAud.pstNotify), AF_TAG_VIEWER_OS);
    if (NULL != g_stAud.pstNotify) {
      g_stAud.pstNotify->lpVtbl = &g_stMmNotVtbl; atomic_init(&g_stAud.pstNotify->lRef, 1);
      atomic_init(&g_stAud.pstNotify->bClosed, DM_FALSE);
      if (FAILED(IMMDeviceEnumerator_RegisterEndpointNotificationCallback(
              g_stAud.pEnum, (IMMNotificationClient *)(void *)g_stAud.pstNotify))) {
        (void)af__mm_rel((IMMNotificationClient *)(void *)g_stAud.pstNotify); g_stAud.pstNotify = NULL;
      }
    }
  }
}

static void af__ensure_notify_safe(void) {
  HRESULT hrCo = E_FAIL;
  AcquireSRWLockExclusive(&g_stAud.stRenLock);
  if ((NULL == g_stAud.pEnum) && af__ensure_mta_locked()) {
    hrCo = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    af__ensure_notify_locked();
    if (SUCCEEDED(hrCo)) { CoUninitialize(); }
  }
  ReleaseSRWLockExclusive(&g_stAud.stRenLock);
}

static bool_t af__open_render_locked(void) {
  IMMDevice *pDev = NULL; WAVEFORMATEX stWfx; HRESULT hrCo = E_FAIL;
  if (!af__ensure_mta_locked()) { return DM_FALSE; }
  hrCo = CoInitializeEx(NULL, COINIT_MULTITHREADED);
  af__ensure_notify_locked();
  if ((NULL != g_stAud.pEnum) &&
      SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(g_stAud.pEnum, eRender, eConsole, &pDev)) && (NULL != pDev)) {
    af__fill_pcm_wfx(&stWfx, 2u);
    if (SUCCEEDED(IMMDevice_Activate(pDev, &kAfIidAudCli, CLSCTX_ALL, NULL, (void **)&g_stAud.pRenCli)) &&
        SUCCEEDED(IAudioClient_Initialize(g_stAud.pRenCli, AUDCLNT_SHAREMODE_SHARED, AF_VW_AUD_FLAGS_CONV, AF_VW_AUD_BUF_HNS, 0, &stWfx, NULL)) &&
        SUCCEEDED(IAudioClient_GetBufferSize(g_stAud.pRenCli, &g_stAud.u32RenBufFrames)) &&
        SUCCEEDED(IAudioClient_GetService(g_stAud.pRenCli, &kAfIidAudRen, (void **)&g_stAud.pRen)) &&
        SUCCEEDED(IAudioClient_Start(g_stAud.pRenCli))) { g_stAud.bRenOpen = DM_TRUE; }
    else { af__close_render_locked(); }
    af__mrel((void **)&pDev);
  }
  if (SUCCEEDED(hrCo)) { CoUninitialize(); }
  return g_stAud.bRenOpen;
}

int af_vw_win_audio_play(dm_in const af_cli_aud_pcm_st *pstPcm) {
  UINT32 u32Pad = 0u, u32Avail = 0u, u32Copy = 0u; BYTE *pDst = NULL;
  bool_t bNotifyLost = DM_FALSE;
  if ((NULL == pstPcm) || (NULL == pstPcm->pi16Samples) || (0u == pstPcm->u32Frames)) { return DM_INVALID; }
  AcquireSRWLockExclusive(&g_stAud.stRenLock);
  if (atomic_exchange(&g_stAud.bRenReopen, DM_FALSE)) {
    af__close_render_locked();
    g_stAud.u32RenFailCnt = 0u; g_stAud.u64RenNextTryMs = 0u; g_stAud.bRenLostNotified = DM_FALSE;
  }
  if (!g_stAud.bRenOpen) {
    uint64 u64Now = GetTickCount64();
    if ((0u != g_stAud.u64RenNextTryMs) && (u64Now < g_stAud.u64RenNextTryMs)) {
      ReleaseSRWLockExclusive(&g_stAud.stRenLock);
      return DM_FAILD;
    }
    if (!af__open_render_locked()) {
      uint64 u64Backoff = (0u == g_stAud.u32RenFailCnt) ? 150u : ((1u == g_stAud.u32RenFailCnt) ? 225u : 300u);
      g_stAud.u32RenFailCnt++;
      g_stAud.u64RenNextTryMs = u64Now + u64Backoff;
      if ((g_stAud.u32RenFailCnt >= 3u) && (!g_stAud.bRenLostNotified)) {
        g_stAud.bRenLostNotified = DM_TRUE;
        bNotifyLost = DM_TRUE;
      }
      ReleaseSRWLockExclusive(&g_stAud.stRenLock);
      if (bNotifyLost) { af_client_on_audio_dev_changed(DM_TRUE, DM_FALSE); }
      return DM_FAILD;
    }
    g_stAud.u32RenFailCnt = 0u; g_stAud.u64RenNextTryMs = 0u; g_stAud.bRenLostNotified = DM_FALSE;
  }
  if (SUCCEEDED(IAudioClient_GetCurrentPadding(g_stAud.pRenCli, &u32Pad)) && (g_stAud.u32RenBufFrames > u32Pad)) {
    u32Avail = g_stAud.u32RenBufFrames - u32Pad;
    u32Copy = (pstPcm->u32Frames <= u32Avail) ? pstPcm->u32Frames : u32Avail;
    if ((u32Copy > 0u) && SUCCEEDED(IAudioRenderClient_GetBuffer(g_stAud.pRen, u32Copy, &pDst)) && (NULL != pDst)) {
      memcpy(pDst, pstPcm->pi16Samples, (size_t)u32Copy * 4u);
      (void)IAudioRenderClient_ReleaseBuffer(g_stAud.pRen, u32Copy, 0u);
    }
  } else { af__close_render_locked(); atomic_store(&g_stAud.bRenReopen, DM_TRUE); }
  ReleaseSRWLockExclusive(&g_stAud.stRenLock);
  return DM_SUCCESS;
}

static bool_t af__dev_is_safe_mic(dm_io IMMDevice *pDev) {
  IPropertyStore *pStore = NULL; PROPVARIANT stV; char acName[256]; acName[0] = '\0';
  if (NULL == pDev) { return DM_FALSE; }
  PropVariantInit(&stV);
  if (SUCCEEDED(IMMDevice_OpenPropertyStore(pDev, STGM_READ, &pStore)) && (NULL != pStore)) {
    if (SUCCEEDED(IPropertyStore_GetValue(pStore, &kAfPkeyDevName, &stV)) &&
        (VT_LPWSTR == stV.vt) && (NULL != stV.pwszVal)) { (void)af_vw_win_w_to_u8(stV.pwszVal, acName, sizeof(acName)); }
    (void)PropVariantClear(&stV); af__mrel((void **)&pStore);
  }
  return (!af_vw_win_mic_is_loopback_name(acName)) ? DM_TRUE : DM_FALSE;
}

static bool_t af__pick_safe_mic_dev(dm_io IMMDeviceEnumerator *pEnum, dm_out IMMDevice **ppOut) {
  IMMDevice *pDef = NULL; IMMDeviceCollection *pColl = NULL; UINT uCnt = 0u, i = 0u;
  *ppOut = NULL;
  if (SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(pEnum, eCapture, eConsole, &pDef)) && (NULL != pDef)) {
    if (af__dev_is_safe_mic(pDef)) { *ppOut = pDef; return DM_TRUE; }
    af__mrel((void **)&pDef);
  }
  if (FAILED(IMMDeviceEnumerator_EnumAudioEndpoints(pEnum, eCapture, DEVICE_STATE_ACTIVE, &pColl)) ||
      (NULL == pColl) || FAILED(IMMDeviceCollection_GetCount(pColl, &uCnt))) { af__mrel((void **)&pColl); return DM_FALSE; }
  for (i = 0u; i < uCnt; i++) {
    IMMDevice *pDev = NULL;
    if (FAILED(IMMDeviceCollection_Item(pColl, i, &pDev)) || (NULL == pDev)) { continue; }
    if (af__dev_is_safe_mic(pDev)) { *ppOut = pDev; af__mrel((void **)&pColl); return DM_TRUE; }
    af__mrel((void **)&pDev);
  }
  af__mrel((void **)&pColl);
  return DM_FALSE;
}

static void af__mic_drain_pkt(dm_io IAudioCaptureClient *pCap, dm_io int16 ai16Acc[AF_VW_AUD_FRAME_SMPS],
                              dm_io uint32 *pu32Acc) {
  BYTE *pData = NULL; UINT32 u32F = 0u; DWORD dwFl = 0u; uint32 u32Off = 0u;
  if (FAILED(IAudioCaptureClient_GetBuffer(pCap, &pData, &u32F, &dwFl, NULL, NULL))) { return; }
  while (u32Off < u32F) {
    uint32 u32Take = ((u32F - u32Off) < (AF_VW_AUD_FRAME_SMPS - *pu32Acc)) ? (u32F - u32Off) : (AF_VW_AUD_FRAME_SMPS - *pu32Acc);
    if (0u != (dwFl & AUDCLNT_BUFFERFLAGS_SILENT)) { memset(ai16Acc + *pu32Acc, 0, (size_t)u32Take * 2u); }
    else { memcpy(ai16Acc + *pu32Acc, ((const int16 *)(const void *)pData) + u32Off, (size_t)u32Take * 2u); }
    *pu32Acc += u32Take; u32Off += u32Take;
    if (AF_VW_AUD_FRAME_SMPS == *pu32Acc) {
      af_cli_aud_pcm_st stOut = {ai16Acc, AF_VW_AUD_FRAME_SMPS, 1u, DM_FALSE};
      (void)af_client_push_mic_pcm(&stOut); *pu32Acc = 0u;
    }
  }
  (void)IAudioCaptureClient_ReleaseBuffer(pCap, u32F);
}

static bool_t af__mic_run_once(dm_io IMMDeviceEnumerator *pEnum) {
  IMMDevice *pDev = NULL; IAudioClient *pCli = NULL; IAudioCaptureClient *pCap = NULL;
  WAVEFORMATEX stWfx; int16 ai16Acc[AF_VW_AUD_FRAME_SMPS]; uint32 u32Acc = 0u;
  bool_t bStarted = DM_FALSE;
  af__fill_pcm_wfx(&stWfx, 1u);
  if (af__pick_safe_mic_dev(pEnum, &pDev) &&
      SUCCEEDED(IMMDevice_Activate(pDev, &kAfIidAudCli, CLSCTX_ALL, NULL, (void **)&pCli)) &&
      SUCCEEDED(IAudioClient_Initialize(pCli, AUDCLNT_SHAREMODE_SHARED, AF_VW_AUD_FLAGS_CONV, AF_VW_AUD_BUF_HNS, 0, &stWfx, NULL)) &&
      SUCCEEDED(IAudioClient_GetService(pCli, &kAfIidAudCap, (void **)&pCap)) &&
      SUCCEEDED(IAudioClient_Start(pCli))) {
    bStarted = DM_TRUE;
    while ((!atomic_load(&g_stAud.bMicStop)) && (!atomic_load(&g_stAud.bMicReopen))) {
      UINT32 u32Pkt = 0u; HRESULT hrPkt = S_OK;
      if (WAIT_OBJECT_0 == WaitForSingleObject(g_stAud.hMicStopEv, 10u)) { break; }
      while (SUCCEEDED(hrPkt = IAudioCaptureClient_GetNextPacketSize(pCap, &u32Pkt)) && (u32Pkt > 0u)) {
        af__mic_drain_pkt(pCap, ai16Acc, &u32Acc);
      }
      if (FAILED(hrPkt)) { break; }
    }
    (void)IAudioClient_Stop(pCli);
  }
  af__mrel((void **)&pCap); af__mrel((void **)&pCli); af__mrel((void **)&pDev);
  return bStarted;
}

static unsigned __stdcall af__mic_thread_main(void *pvArg) {
  HRESULT hrCo = CoInitializeEx(NULL, COINIT_MULTITHREADED);
  IMMDeviceEnumerator *pEnum = NULL;
  uint32 u32FailCnt = 0u;
  bool_t bNotified = DM_FALSE;
  (void)pvArg;
  if (SUCCEEDED(CoCreateInstance(&kAfClsidMmEnum, NULL, CLSCTX_ALL, &kAfIidMmEnum, (void **)&pEnum)) && (NULL != pEnum)) {
    while (!atomic_load(&g_stAud.bMicStop)) {
      DWORD dwWait = 150u;
      atomic_store(&g_stAud.bMicReopen, DM_FALSE);
      if (af__mic_run_once(pEnum)) {
        u32FailCnt = 0u; bNotified = DM_FALSE;
      } else {
        u32FailCnt++;
        dwWait = (1u == u32FailCnt) ? 150u : ((2u == u32FailCnt) ? 225u : 300u);
        if ((u32FailCnt >= 3u) && (!bNotified) && (!atomic_load(&g_stAud.bMicStop))) {
          bNotified = DM_TRUE;
          af_client_on_audio_dev_changed(DM_FALSE, DM_TRUE);
        }
      }
      if ((!atomic_load(&g_stAud.bMicStop)) && (WAIT_OBJECT_0 == WaitForSingleObject(g_stAud.hMicStopEv, dwWait))) { break; }
    }
    af__mrel((void **)&pEnum);
  }
  if (SUCCEEDED(hrCo)) { CoUninitialize(); }
  return 0u;
}

int af_vw_win_audio_mic_ctrl(dm_in bool_t bEnable, dm_in bool_t bLoopbackGuard) {
  bool_t bWant = (bEnable && (!bLoopbackGuard)) ? DM_TRUE : DM_FALSE;
  if (bWant) { af__ensure_notify_safe(); }
  AcquireSRWLockExclusive(&g_stAud.stMicLock);
  if (!bWant) {
    atomic_store(&g_stAud.bMicStop, DM_TRUE);
    if (NULL != g_stAud.hMicStopEv) { (void)SetEvent(g_stAud.hMicStopEv); }
    if (NULL != g_stAud.hMicThr) { (void)WaitForSingleObject(g_stAud.hMicThr, 2000u); (void)CloseHandle(g_stAud.hMicThr); g_stAud.hMicThr = NULL; }
    if (NULL != g_stAud.hMicStopEv) { (void)CloseHandle(g_stAud.hMicStopEv); g_stAud.hMicStopEv = NULL; }
    g_stAud.bMicOpen = DM_FALSE;
    ReleaseSRWLockExclusive(&g_stAud.stMicLock);
    return DM_SUCCESS;
  }
  if (!g_stAud.bMicOpen) {
    atomic_store(&g_stAud.bMicStop, DM_FALSE); atomic_store(&g_stAud.bMicReopen, DM_FALSE);
    g_stAud.hMicStopEv = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (NULL != g_stAud.hMicStopEv) {
      uintptr_t uThr = _beginthreadex(NULL, 0u, af__mic_thread_main, NULL, 0u, NULL);
      if (0u != uThr) { g_stAud.hMicThr = (HANDLE)uThr; g_stAud.bMicOpen = DM_TRUE; }
      else { (void)CloseHandle(g_stAud.hMicStopEv); g_stAud.hMicStopEv = NULL; }
    }
  }
  ReleaseSRWLockExclusive(&g_stAud.stMicLock);
  return DM_SUCCESS;
}

void af_vw_win_audio_fini(void) {
  (void)af_vw_win_audio_mic_ctrl(DM_FALSE, DM_TRUE);
  AcquireSRWLockExclusive(&g_stAud.stRenLock);
  af__close_render_locked();
  if ((NULL != g_stAud.pEnum) && (NULL != g_stAud.pstNotify)) {
    atomic_store(&g_stAud.pstNotify->bClosed, DM_TRUE);
    (void)IMMDeviceEnumerator_UnregisterEndpointNotificationCallback(
        g_stAud.pEnum, (IMMNotificationClient *)(void *)g_stAud.pstNotify);
    (void)af__mm_rel((IMMNotificationClient *)(void *)g_stAud.pstNotify);
    g_stAud.pstNotify = NULL;
  }
  af__mrel((void **)&g_stAud.pEnum);
  af__stop_mta_locked();
  ReleaseSRWLockExclusive(&g_stAud.stRenLock);
}
