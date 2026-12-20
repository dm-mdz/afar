/**
 * @file    af_vw_mac_media.m
 * @brief   macOS AudioUnit 48kHz 播放/采麦(排 AfarMicDriver)、Keychain/TouchID、IOKit 电量与 Bonjour。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "vw_mac_media"

#include "af_vw_mac_internal.h"
#include <dm/log.h>
#include <dm/mem.h>
#include "plat/af_objc_undef.h"

#import <AppKit/AppKit.h>
#import <AudioToolbox/AudioToolbox.h>
#import <CoreAudio/CoreAudio.h>
#import <Foundation/Foundation.h>
#import <IOKit/ps/IOPSKeys.h>
#import <IOKit/ps/IOPowerSources.h>
#import <IOKit/pwr_mgt/IOPMLib.h>
#import <LocalAuthentication/LocalAuthentication.h>
#import <Security/Security.h>

#include <arpa/inet.h>
#include <ctype.h>
#include <math.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define AF_MAC_KEYCHAIN_SVC "io.afar.client"
#define AF_MAC_AUD_RATE     48000u
#define AF_MAC_PLAY_CAP     32768u
#define AF_MAC_PLAY_MASK    (AF_MAC_PLAY_CAP - 1u)
#define AF_MAC_PLAY_PREBUF  2880u
#define AF_MAC_PLAY_MAX_LAG 15360u
#define AF_MAC_PLAY_TRIM    3840u
#define AF_MAC_MIC_FRAME    960u

static pthread_mutex_t g_stAudMtx = PTHREAD_MUTEX_INITIALIZER;
static AudioUnit g_pOutUnit = NULL, g_pMicUnit = NULL;
static bool_t g_bMicRunning = DM_FALSE;
static _Atomic bool_t g_bOutRunning = DM_FALSE, g_bAudioAccepting = DM_FALSE, g_bPlayPrimed = DM_FALSE;
static _Atomic uint32 g_u32PlayW = 0u, g_u32PlayR = 0u;
static int16 g_ai16PlayRing[AF_MAC_PLAY_CAP], g_ai16MicAccum[AF_MAC_MIC_FRAME], g_ai16MicScratch[4096];
static uint32 g_u32MicAccumCnt = 0u;
static CFRunLoopSourceRef g_pPwrRunLoopSrc = NULL;
static dispatch_queue_t g_oAudHotplugQ = nil;
static bool_t g_bCaListenersReg = DM_FALSE;
static IOPMAssertionID g_u32SleepAssertId = 0u;
static bool_t g_bSleepAsserted = DM_FALSE;
static id g_oSleepObs = nil, g_oWakeObs = nil;

/* ---- 1. Keychain 精确错误码映射与读写删（LLD-03 §6 / TC-L1-14） ---- */

int af_vw_mac_keychain_map_status(dm_in int32 i32OsStatus) {
  if (errSecSuccess == i32OsStatus) { return DM_SUCCESS; }
  if (errSecItemNotFound == i32OsStatus) { return DM_NOT_FOUND; }
  if ((errSecInteractionNotAllowed == i32OsStatus) || (errSecAuthFailed == i32OsStatus) ||
      (errSecUserCanceled == i32OsStatus) || (errSecMissingEntitlement == i32OsStatus)) {
    DM_LOG_WARN("macOS Keychain unavailable status=%d", (int)i32OsStatus);
    return AF_ERR_CLI_KEYRING_UNAVAIL;
  }
  DM_LOG_WARN("macOS Keychain error status=%d", (int)i32OsStatus);
  return AF_ERR_CLI_KEYRING_UNAVAIL;
}

static NSMutableDictionary *af__kc_base_query(dm_in NSString *oAcct) {
  return [@{
    (__bridge id)kSecClass : (__bridge id)kSecClassGenericPassword,
    (__bridge id)kSecAttrService : @AF_MAC_KEYCHAIN_SVC,
    (__bridge id)kSecAttrAccount : oAcct
  } mutableCopy];
}

int af_vw_mac_secret_set(dm_in const char *pcKey, dm_in const char *pcVal) {
  if ((NULL == pcKey) || ('\0' == pcKey[0]) || (NULL == pcVal)) { return AF_ERR_CLI_BAD_ARG; }
  @autoreleasepool {
    NSString *oAcct = [NSString stringWithUTF8String:pcKey];
    if (nil == oAcct) { return AF_ERR_CLI_BAD_ARG; }
    NSMutableData *oVal = [NSMutableData dataWithBytes:pcVal length:strlen(pcVal)];
    NSMutableDictionary *oAdd = af__kc_base_query(oAcct);
    oAdd[(__bridge id)kSecAttrAccessible] = (__bridge id)kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly;
    oAdd[(__bridge id)kSecValueData] = oVal;
    OSStatus iSt = SecItemAdd((__bridge CFDictionaryRef)oAdd, NULL);
    if (errSecDuplicateItem == iSt) {
      iSt = SecItemUpdate((__bridge CFDictionaryRef)af__kc_base_query(oAcct),
                          (__bridge CFDictionaryRef)@{(__bridge id)kSecValueData : oVal});
    }
    if (oVal.length > 0u) { dm_mem_zeroize(oVal.mutableBytes, oVal.length); }
    return af_vw_mac_keychain_map_status((int32)iSt);
  }
}

int af_vw_mac_secret_get(dm_in const char *pcKey, dm_out char *pcBuf, dm_in size_t uCap) {
  if ((NULL == pcKey) || ('\0' == pcKey[0]) || (NULL == pcBuf) || (0u == uCap)) { return AF_ERR_CLI_BAD_ARG; }
  pcBuf[0] = '\0';
  @autoreleasepool {
    NSString *oAcct = [NSString stringWithUTF8String:pcKey];
    if (nil == oAcct) { return AF_ERR_CLI_BAD_ARG; }
    NSMutableDictionary *oQ = af__kc_base_query(oAcct);
    oQ[(__bridge id)kSecMatchLimit] = (__bridge id)kSecMatchLimitOne;
    oQ[(__bridge id)kSecReturnData] = @YES;
    CFTypeRef pOut = NULL;
    OSStatus iSt = SecItemCopyMatching((__bridge CFDictionaryRef)oQ, &pOut);
    if (errSecSuccess != iSt) {
      if (NULL != pOut) { CFRelease(pOut); }
      return af_vw_mac_keychain_map_status((int32)iSt);
    }
    NSData *oData = (__bridge_transfer NSData *)pOut;
    if (![oData isKindOfClass:[NSData class]]) { return DM_NOT_FOUND; }
    size_t uCopy = (oData.length < (uCap - 1u)) ? oData.length : (uCap - 1u);
    if (uCopy > 0u) { memcpy(pcBuf, oData.bytes, uCopy); }
    pcBuf[uCopy] = '\0';
    return DM_SUCCESS;
  }
}

int af_vw_mac_secret_del(dm_in const char *pcKey) {
  if ((NULL == pcKey) || ('\0' == pcKey[0])) { return AF_ERR_CLI_BAD_ARG; }
  @autoreleasepool {
    NSString *oAcct = [NSString stringWithUTF8String:pcKey];
    if (nil == oAcct) { return AF_ERR_CLI_BAD_ARG; }
    return af_vw_mac_keychain_map_status((int32)SecItemDelete((__bridge CFDictionaryRef)af__kc_base_query(oAcct)));
  }
}

int af_vw_mac_biometric_auth(dm_in const char *pcReason, dm_out char *pcErrCode, dm_in size_t uCap) {
  if ((NULL != pcErrCode) && (uCap > 0u)) { pcErrCode[0] = '\0'; }
  @autoreleasepool {
    LAContext *oCtx = [[LAContext alloc] init];
    NSError *oErr = nil;
    if (![oCtx canEvaluatePolicy:LAPolicyDeviceOwnerAuthenticationWithBiometrics error:&oErr]) {
      if ((NULL != pcErrCode) && (uCap > 0u)) { (void)snprintf(pcErrCode, uCap, "not_available"); }
      return AF_ERR_CLI_UNSUPPORTED;
    }
    NSString *oRsn = ((NULL != pcReason) && ('\0' != pcReason[0]))
                         ? ([NSString stringWithUTF8String:pcReason] ?: @"Afar Authentication")
                         : @"Afar Authentication";
    dispatch_semaphore_t oSem = dispatch_semaphore_create(0);
    __block BOOL bOk = NO;
    __block NSInteger iCode = 0;
    [oCtx evaluatePolicy:LAPolicyDeviceOwnerAuthenticationWithBiometrics localizedReason:oRsn
                   reply:^(BOOL bSuc, NSError *oE) {
                     bOk = bSuc; iCode = (nil != oE) ? oE.code : 0; dispatch_semaphore_signal(oSem);
                   }];
    (void)dispatch_semaphore_wait(oSem, dispatch_time(DISPATCH_TIME_NOW, 30LL * NSEC_PER_SEC));
    if (bOk) { return DM_SUCCESS; }
    if ((NULL != pcErrCode) && (uCap > 0u)) {
      const char *pcC = ((LAErrorUserCancel == iCode) || (LAErrorSystemCancel == iCode))
                            ? "biometric_cancelled" : "not_available";
      (void)snprintf(pcErrCode, uCap, "%s", pcC);
    }
    return AF_ERR_CLI_UNSUPPORTED;
  }
}

/* ---- 2. IOKit 电源与内建电池探针（台式 Mac 恒为 has_battery=DM_FALSE） ---- */

static bool_t af__cf_dict_int(dm_in CFDictionaryRef pDict, dm_in CFStringRef pKey, dm_out int32 *pi32Out) {
  CFTypeRef pVal = CFDictionaryGetValue(pDict, pKey);
  int iNum = 0;
  if ((NULL == pVal) || (CFGetTypeID(pVal) != CFNumberGetTypeID()) ||
      (!CFNumberGetValue((CFNumberRef)pVal, kCFNumberIntType, &iNum))) { return DM_FALSE; }
  *pi32Out = (int32)iNum;
  return DM_TRUE;
}

static bool_t af__parse_internal_battery(dm_in CFDictionaryRef pDesc, dm_out int32 *pi32Pct,
                                         dm_out bool_t *pbCharging) {
  CFTypeRef pType = (NULL != pDesc) ? CFDictionaryGetValue(pDesc, CFSTR(kIOPSTypeKey)) : NULL;
  CFTypeRef pChg = NULL;
  int32 i32Cur = 0, i32Max = 100, i32Pct = 0;
  if ((NULL == pType) || (CFGetTypeID(pType) != CFStringGetTypeID()) ||
      (!CFEqual(pType, CFSTR(kIOPSInternalBatteryType)))) { return DM_FALSE; }
  if (af__cf_dict_int(pDesc, CFSTR(kIOPSCurrentCapacityKey), &i32Cur) &&
      af__cf_dict_int(pDesc, CFSTR(kIOPSMaxCapacityKey), &i32Max) && (i32Max > 0)) {
    i32Pct = (i32Cur * 100) / i32Max;
    if (i32Pct < 0) { i32Pct = 0; }
    if (i32Pct > 100) { i32Pct = 100; }
  }
  *pi32Pct = i32Pct;
  pChg = CFDictionaryGetValue(pDesc, CFSTR(kIOPSIsChargingKey));
  *pbCharging = ((NULL != pChg) && (CFGetTypeID(pChg) == CFBooleanGetTypeID()) &&
                 CFBooleanGetValue((CFBooleanRef)pChg)) ? DM_TRUE : DM_FALSE;
  return DM_TRUE;
}

void af_vw_mac_probe_battery(dm_out bool_t *pbHasBat, dm_out int32 *pi32Pct, dm_out bool_t *pbCharging) {
  bool_t bHas = DM_FALSE, bChg = DM_FALSE;
  int32 i32Pct = -1;
  CFTypeRef pBlob = IOPSCopyPowerSourcesInfo();
  CFArrayRef pList = (NULL != pBlob) ? IOPSCopyPowerSourcesList(pBlob) : NULL;
  if (NULL != pList) {
    CFIndex iCnt = CFArrayGetCount(pList);
    for (CFIndex i = 0; i < iCnt; i++) {
      CFDictionaryRef pDesc = IOPSGetPowerSourceDescription(pBlob, CFArrayGetValueAtIndex(pList, i));
      if (af__parse_internal_battery(pDesc, &i32Pct, &bChg)) { bHas = DM_TRUE; break; }
    }
    CFRelease(pList);
  }
  if (NULL != pBlob) { CFRelease(pBlob); }
  if (NULL != pbHasBat) { *pbHasBat = bHas; }
  if (NULL != pi32Pct) { *pi32Pct = bHas ? i32Pct : -1; }
  if (NULL != pbCharging) { *pbCharging = bHas ? bChg : DM_FALSE; }
}
static void af__on_power_changed(void *pvCtx) {
  bool_t bHas = DM_FALSE, bChg = DM_FALSE; int32 i32Pct = -1;
  (void)pvCtx; af_vw_mac_probe_battery(&bHas, &i32Pct, &bChg);
  af_client_on_battery_changed(bHas, i32Pct, bChg);
}
static uint16 af__probe_display_max_fps(void) {
  NSInteger iMax = 0;
  @autoreleasepool {
    for (NSScreen *oScr in [NSScreen screens]) {
      if (@available(macOS 12.0, *)) {
        if (oScr.maximumFramesPerSecond > iMax) { iMax = oScr.maximumFramesPerSecond; }
      }
    }
    if (iMax <= 0) {
      CGDisplayModeRef pMode = CGDisplayCopyDisplayMode(CGMainDisplayID());
      if (NULL != pMode) {
        double dHz = CGDisplayModeGetRefreshRate(pMode);
        CGDisplayModeRelease(pMode);
        iMax = (NSInteger)llround(dHz);
      }
    }
  }
  return (iMax >= 110) ? 120u : 60u;
}
void af_vw_mac_probe_caps(dm_out af_cli_caps_st *pstCaps) {
  bool_t b420 = DM_FALSE, b444 = DM_FALSE;
  if (NULL == pstCaps) { return; }
  (void)snprintf(pstCaps->acPlatform, sizeof(pstCaps->acPlatform), "macos");
  pstCaps->bIsDesktop = DM_TRUE; pstCaps->bSidecar = DM_FALSE; pstCaps->bBtKbd = DM_FALSE;
  af_vw_mac_probe_battery(&pstCaps->bHasBattery, &pstCaps->i32BatteryPct, &pstCaps->bBatteryCharging);
  af_vw_mac_gfx_probe_hevc(&b420, &b444); pstCaps->bCodec444 = b444;
  pstCaps->u16MaxFps = af__probe_display_max_fps();
  (void)snprintf(pstCaps->acEscapeHotkey, sizeof(pstCaps->acEscapeHotkey), "Ctrl+Alt+Shift+Q");
}

/* ---- 3. NSNetServiceBrowser 浏览 _afar._tcp. ---- */

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

@interface AFVwMdnsBrowser : NSObject <NSNetServiceBrowserDelegate, NSNetServiceDelegate>
@property(nonatomic, strong) NSNetServiceBrowser *browser;
@property(nonatomic, strong) NSMutableArray<NSNetService *> *resolving;
@property(nonatomic, strong) NSMutableArray<NSNetService *> *resolved;
@end

@implementation AFVwMdnsBrowser
- (instancetype)init {
  self = [super init];
  if (nil != self) {
    _browser = [[NSNetServiceBrowser alloc] init]; _browser.delegate = self;
    _resolving = [NSMutableArray array]; _resolved = [NSMutableArray array];
  }
  return self;
}
- (void)netServiceBrowser:(NSNetServiceBrowser *)oB didFindService:(NSNetService *)oSvc moreComing:(BOOL)bMore {
  (void)oB; (void)bMore; oSvc.delegate = self; [self.resolving addObject:oSvc]; [oSvc resolveWithTimeout:1.2];
}
- (void)netServiceDidResolveAddress:(NSNetService *)oS {
  if (![self.resolved containsObject:oS]) { [self.resolved addObject:oS]; }
}
- (void)netService:(NSNetService *)oS didNotResolve:(NSDictionary<NSString *, NSNumber *> *)oE { (void)oS; (void)oE; }
@end

static void af__add_mdns_addr(dm_io af_cli_mdns_item_st *pstIt, dm_in NSData *oAddrData) {
  const struct sockaddr *pstSa = (const struct sockaddr *)oAddrData.bytes;
  char acIp[INET6_ADDRSTRLEN], acFmt[64];
  if ((pstIt->u32AddrCnt >= AF_CLI_MAX_ADDRS) || (NULL == pstSa) ||
      (oAddrData.length < sizeof(struct sockaddr))) { return; }
  memset(acIp, 0, sizeof(acIp));
  if (AF_INET == pstSa->sa_family) {
    const struct sockaddr_in *pstIn = (const struct sockaddr_in *)pstSa;
    if (NULL == inet_ntop(AF_INET, &pstIn->sin_addr, acIp, sizeof(acIp))) { return; }
    (void)snprintf(acFmt, sizeof(acFmt), "%s:%u", acIp, (unsigned)pstIt->u16Port);
  } else if (AF_INET6 == pstSa->sa_family) {
    const struct sockaddr_in6 *pstIn6 = (const struct sockaddr_in6 *)pstSa;
    if (IN6_IS_ADDR_LINKLOCAL(&pstIn6->sin6_addr) ||
        (NULL == inet_ntop(AF_INET6, &pstIn6->sin6_addr, acIp, sizeof(acIp)))) { return; }
    (void)snprintf(acFmt, sizeof(acFmt), "[%s]:%u", acIp, (unsigned)pstIt->u16Port);
  } else { return; }
  for (uint32 k = 0u; k < pstIt->u32AddrCnt; k++) { if (0 == strcmp(pstIt->aacAddrs[k], acFmt)) { return; } }
  (void)snprintf(pstIt->aacAddrs[pstIt->u32AddrCnt++], 64u, "%s", acFmt);
}
static void af__txt_copy(dm_in NSData *oData, dm_out char *pcDst, dm_in size_t uCap) {
  if (nil == oData) { return; }
  NSString *oS = [[NSString alloc] initWithData:oData encoding:NSUTF8StringEncoding];
  if (nil != oS) { (void)snprintf(pcDst, uCap, "%s", oS.UTF8String); }
}
static void af__extract_svc_item(dm_in NSNetService *oSvc, dm_out af_cli_mdns_item_st *pstIt) {
  memset(pstIt, 0, sizeof(*pstIt));
  (void)snprintf(pstIt->acName, sizeof(pstIt->acName), "%s", oSvc.name.UTF8String ?: "");
  (void)snprintf(pstIt->acHost, sizeof(pstIt->acHost), "%s", oSvc.hostName.UTF8String ?: "");
  pstIt->u16Port = (oSvc.port > 0) ? (uint16)oSvc.port : AF_DEFAULT_PORT;
  if (nil != oSvc.TXTRecordData) {
    NSDictionary<NSString *, NSData *> *oD = [NSNetService dictionaryFromTXTRecordData:oSvc.TXTRecordData];
    af__txt_copy(oD[@"host_os"] ?: oD[@"os"], pstIt->acHostOs, sizeof(pstIt->acHostOs));
    af__txt_copy(oD[@"fp"] ?: oD[@"fingerprint"], pstIt->acFpHint, sizeof(pstIt->acFpHint));
  }
  for (NSData *oAddr in oSvc.addresses) { af__add_mdns_addr(pstIt, oAddr); }
}

int af_vw_mac_mdns_browse(dm_in uint32 u32TimeoutMs, dm_out af_cli_mdns_item_st *pastOut,
                          dm_in uint32 u32Cap, dm_out uint32 *pu32Count) {
  uint32 u32Wait = (u32TimeoutMs > 0u) ? u32TimeoutMs : 1500u;
  if ((NULL == pastOut) || (0u == u32Cap) || (NULL == pu32Count)) { return AF_ERR_CLI_BAD_ARG; }
  *pu32Count = 0u;
  @autoreleasepool {
    AFVwMdnsBrowser *oDel = [[AFVwMdnsBrowser alloc] init];
    NSRunLoop *oRl = [NSRunLoop currentRunLoop];
    [oDel.browser scheduleInRunLoop:oRl forMode:NSDefaultRunLoopMode];
    [oDel.browser searchForServicesOfType:@"_afar._tcp." inDomain:@"local."];
    NSDate *oEnd = [NSDate dateWithTimeIntervalSinceNow:((NSTimeInterval)u32Wait / 1000.0)];
    while ([oEnd timeIntervalSinceNow] > 0.0) {
      [oRl runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
    }
    [oDel.browser stop];
    [oDel.browser removeFromRunLoop:oRl forMode:NSDefaultRunLoopMode];
    uint32 u32N = 0u;
    for (NSNetService *oSvc in oDel.resolved) {
      if (u32N >= u32Cap) { break; }
      af_cli_mdns_item_st stItem;
      af__extract_svc_item(oSvc, &stItem);
      if (stItem.u32AddrCnt > 0u) { pastOut[u32N++] = stItem; }
    }
    for (NSNetService *oSvc in oDel.resolving) { [oSvc stop]; }
    *pu32Count = u32N;
  }
  return DM_SUCCESS;
}

#pragma clang diagnostic pop

/* ---- 4. AudioUnit 48kHz 立体声播放与防回环采麦（排除 AfarMicDriver） ---- */

static bool_t af__str_contains_ci(dm_in const char *pcHay, dm_in const char *pcNeed) {
  size_t uH = (NULL != pcHay) ? strlen(pcHay) : 0u, uN = (NULL != pcNeed) ? strlen(pcNeed) : 0u;
  if ((0u == uN) || (uN > uH)) { return DM_FALSE; }
  for (size_t i = 0u; i <= (uH - uN); i++) {
    bool_t bOk = DM_TRUE;
    for (size_t j = 0u; j < uN; j++) {
      if (tolower((unsigned char)pcHay[i + j]) != tolower((unsigned char)pcNeed[j])) { bOk = DM_FALSE; break; }
    }
    if (bOk) { return DM_TRUE; }
  }
  return DM_FALSE;
}

bool_t af_vw_mac_audio_uid_is_loopback(dm_in const char *pcUid, dm_in const char *pcName) {
  static const char *const k_apcBan[4] = {"afarmicdriver", "com.afar.driver.mic", "afar virtual mic", "afarmic"};
  for (size_t i = 0u; i < 4u; i++) {
    if (af__str_contains_ci(pcUid, k_apcBan[i]) || af__str_contains_ci(pcName, k_apcBan[i])) { return DM_TRUE; }
  }
  return DM_FALSE;
}

static bool_t af__ca_dev_str(dm_in AudioDeviceID uDev, dm_in AudioObjectPropertySelector uSel,
                             dm_out char *pcBuf, dm_in size_t uCap) {
  AudioObjectPropertyAddress stA = {uSel, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
  CFStringRef pStr = NULL;
  UInt32 uSz = (UInt32)sizeof(pStr);
  bool_t bOk = DM_FALSE;
  pcBuf[0] = '\0';
  if ((noErr != AudioObjectGetPropertyData(uDev, &stA, 0u, NULL, &uSz, &pStr)) || (NULL == pStr)) { return DM_FALSE; }
  bOk = CFStringGetCString(pStr, pcBuf, (CFIndex)uCap, kCFStringEncodingUTF8) ? DM_TRUE : DM_FALSE;
  CFRelease(pStr);
  return bOk;
}

static bool_t af__ca_dev_has_input(dm_in AudioDeviceID uDev) {
  AudioObjectPropertyAddress stA = {kAudioDevicePropertyStreamConfiguration, kAudioObjectPropertyScopeInput,
                                    kAudioObjectPropertyElementMain};
  UInt32 uSz = 0u;
  AudioBufferList *pstAbl = NULL;
  bool_t bHas = DM_FALSE;
  if ((noErr != AudioObjectGetPropertyDataSize(uDev, &stA, 0u, NULL, &uSz)) || (uSz < sizeof(AudioBufferList))) { return DM_FALSE; }
  pstAbl = (AudioBufferList *)dm_malloc_tag((size_t)uSz, AF_TAG_VIEWER_OS);
  if (NULL == pstAbl) { return DM_FALSE; }
  if (noErr == AudioObjectGetPropertyData(uDev, &stA, 0u, NULL, &uSz, pstAbl)) {
    for (UInt32 i = 0u; i < pstAbl->mNumberBuffers; i++) {
      if (pstAbl->mBuffers[i].mNumberChannels > 0u) { bHas = DM_TRUE; break; }
    }
  }
  dm_free_tag(pstAbl);
  return bHas;
}

static bool_t af__ca_is_safe_mic(dm_in AudioDeviceID uDev) {
  char acUid[128], acName[128];
  if ((kAudioObjectUnknown == uDev) || (!af__ca_dev_has_input(uDev))) { return DM_FALSE; }
  (void)af__ca_dev_str(uDev, kAudioDevicePropertyDeviceUID, acUid, sizeof(acUid));
  (void)af__ca_dev_str(uDev, kAudioObjectPropertyName, acName, sizeof(acName));
  return af_vw_mac_audio_uid_is_loopback(acUid, acName) ? DM_FALSE : DM_TRUE;
}

static AudioDeviceID af__ca_find_safe_mic(void) {
  AudioObjectPropertyAddress stDef = {kAudioHardwarePropertyDefaultInputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
  AudioDeviceID uDef = kAudioObjectUnknown, uFound = kAudioObjectUnknown;
  UInt32 uSz = (UInt32)sizeof(uDef);
  if ((noErr == AudioObjectGetPropertyData(kAudioObjectSystemObject, &stDef, 0u, NULL, &uSz, &uDef)) && af__ca_is_safe_mic(uDef)) {
    return uDef;
  }
  AudioObjectPropertyAddress stAll = {kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
  uSz = 0u;
  if ((noErr != AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &stAll, 0u, NULL, &uSz)) || (uSz < sizeof(AudioDeviceID))) {
    return kAudioObjectUnknown;
  }
  AudioDeviceID *puDevs = (AudioDeviceID *)dm_malloc_tag((size_t)uSz, AF_TAG_VIEWER_OS);
  if (NULL == puDevs) { return kAudioObjectUnknown; }
  if (noErr == AudioObjectGetPropertyData(kAudioObjectSystemObject, &stAll, 0u, NULL, &uSz, puDevs)) {
    for (UInt32 i = 0u; i < (uSz / (UInt32)sizeof(AudioDeviceID)); i++) {
      if (af__ca_is_safe_mic(puDevs[i])) { uFound = puDevs[i]; break; }
    }
  }
  dm_free_tag(puDevs);
  return uFound;
}

static AudioStreamBasicDescription af__make_s16_asbd(dm_in uint32 u32Ch) {
  AudioStreamBasicDescription stA = {0};
  stA.mSampleRate = (Float64)AF_MAC_AUD_RATE; stA.mFormatID = kAudioFormatLinearPCM;
  stA.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
  stA.mFramesPerPacket = 1u; stA.mChannelsPerFrame = u32Ch;
  stA.mBitsPerChannel = 16u; stA.mBytesPerFrame = u32Ch * 2u; stA.mBytesPerPacket = u32Ch * 2u;
  return stA;
}

static void af__dispose_unit(dm_io AudioUnit *ppUnit) {
  if (NULL != *ppUnit) {
    (void)AudioOutputUnitStop(*ppUnit); (void)AudioUnitUninitialize(*ppUnit);
    (void)AudioComponentInstanceDispose(*ppUnit); *ppUnit = NULL;
  }
}

static OSStatus af__play_render_cb(void *pvRef, AudioUnitRenderActionFlags *puFl, const AudioTimeStamp *pTs,
                                   UInt32 uBus, UInt32 uFrames, AudioBufferList *pIoData) {
  (void)pvRef; (void)puFl; (void)pTs; (void)uBus;
  if ((NULL == pIoData) || (0u == pIoData->mNumberBuffers) || (NULL == pIoData->mBuffers[0].mData)) { return noErr; }
  int16 *pi16Out = (int16 *)pIoData->mBuffers[0].mData;
  uint32 u32Want = uFrames * 2u;
  uint32 u32R = atomic_load_explicit(&g_u32PlayR, memory_order_relaxed);
  uint32 u32W = atomic_load_explicit(&g_u32PlayW, memory_order_acquire);
  uint32 u32Avail = u32W - u32R;
  if (!atomic_load_explicit(&g_bPlayPrimed, memory_order_acquire)) {
    if (u32Avail < AF_MAC_PLAY_PREBUF) {
      memset(pi16Out, 0, (size_t)u32Want * sizeof(int16));
      return noErr;
    }
    atomic_store_explicit(&g_bPlayPrimed, DM_TRUE, memory_order_release);
  }
  if (u32Avail > AF_MAC_PLAY_MAX_LAG) { u32R = u32W - AF_MAC_PLAY_TRIM; u32Avail = AF_MAC_PLAY_TRIM; }
  uint32 u32Take = (u32Want < u32Avail) ? u32Want : u32Avail;
  for (uint32 i = 0u; i < u32Take; i++) { pi16Out[i] = g_ai16PlayRing[(u32R + i) & AF_MAC_PLAY_MASK]; }
  if (u32Take < u32Want) {
    memset(pi16Out + u32Take, 0, (size_t)(u32Want - u32Take) * sizeof(int16));
    if (0u == u32Avail) { atomic_store_explicit(&g_bPlayPrimed, DM_FALSE, memory_order_release); }
  }
  atomic_store_explicit(&g_u32PlayR, u32R + u32Take, memory_order_release);
  return noErr;
}

static int af__ensure_out_unit_locked(void) {
  if (atomic_load_explicit(&g_bOutRunning, memory_order_acquire) && (NULL != g_pOutUnit)) { return DM_SUCCESS; }
  AudioComponentDescription stD = {kAudioUnitType_Output, kAudioUnitSubType_DefaultOutput, kAudioUnitManufacturer_Apple, 0u, 0u};
  AudioComponent pComp = AudioComponentFindNext(NULL, &stD);
  if ((NULL == pComp) || (noErr != AudioComponentInstanceNew(pComp, &g_pOutUnit))) { return DM_FAILD; }
  AudioStreamBasicDescription stAsbd = af__make_s16_asbd(2u);
  AURenderCallbackStruct stCb = {af__play_render_cb, NULL};
  if ((noErr != AudioUnitSetProperty(g_pOutUnit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0u, &stAsbd, sizeof(stAsbd))) ||
      (noErr != AudioUnitSetProperty(g_pOutUnit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0u, &stCb, sizeof(stCb))) ||
      (noErr != AudioUnitInitialize(g_pOutUnit)) || (noErr != AudioOutputUnitStart(g_pOutUnit))) {
    af__dispose_unit(&g_pOutUnit); return DM_FAILD;
  }
  atomic_store_explicit(&g_bOutRunning, DM_TRUE, memory_order_release);
  return DM_SUCCESS;
}

static OSStatus af__mic_input_cb(void *pvRef, AudioUnitRenderActionFlags *puFl, const AudioTimeStamp *pTs,
                                 UInt32 uBus, UInt32 uFrames, AudioBufferList *pIoData) {
  (void)pvRef; (void)pIoData;
  if ((NULL == g_pMicUnit) || (0u == uFrames) || (uFrames > 4096u)) { return noErr; }
  AudioBufferList stAbl;
  stAbl.mNumberBuffers = 1u; stAbl.mBuffers[0].mNumberChannels = 1u;
  stAbl.mBuffers[0].mDataByteSize = uFrames * (UInt32)sizeof(int16); stAbl.mBuffers[0].mData = g_ai16MicScratch;
  if (noErr != AudioUnitRender(g_pMicUnit, puFl, pTs, uBus, uFrames, &stAbl)) { return noErr; }
  for (UInt32 i = 0u; i < uFrames; i++) {
    g_ai16MicAccum[g_u32MicAccumCnt++] = g_ai16MicScratch[i];
    if (AF_MAC_MIC_FRAME == g_u32MicAccumCnt) {
      af_cli_aud_pcm_st stPcm = {g_ai16MicAccum, AF_MAC_MIC_FRAME, 1u, DM_FALSE};
      (void)af_client_push_mic_pcm(&stPcm);
      g_u32MicAccumCnt = 0u;
    }
  }
  return noErr;
}

static int af__start_mic_locked(void) {
  if (g_bMicRunning && (NULL != g_pMicUnit)) { return DM_SUCCESS; }
  AudioDeviceID uMic = af__ca_find_safe_mic();
  if (kAudioObjectUnknown == uMic) { return AF_ERR_CLI_UNSUPPORTED; }
  AudioComponentDescription stD = {kAudioUnitType_Output, kAudioUnitSubType_HALOutput, kAudioUnitManufacturer_Apple, 0u, 0u};
  AudioComponent pComp = AudioComponentFindNext(NULL, &stD);
  if ((NULL == pComp) || (noErr != AudioComponentInstanceNew(pComp, &g_pMicUnit))) { return DM_FAILD; }
  UInt32 uEn = 1u, uDis = 0u;
  AudioStreamBasicDescription stAsbd = af__make_s16_asbd(1u);
  AURenderCallbackStruct stCb = {af__mic_input_cb, NULL};
  if ((noErr != AudioUnitSetProperty(g_pMicUnit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Input, 1u, &uEn, sizeof(uEn))) ||
      (noErr != AudioUnitSetProperty(g_pMicUnit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Output, 0u, &uDis, sizeof(uDis))) ||
      (noErr != AudioUnitSetProperty(g_pMicUnit, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0u, &uMic, sizeof(uMic))) ||
      (noErr != AudioUnitSetProperty(g_pMicUnit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 1u, &stAsbd, sizeof(stAsbd))) ||
      (noErr != AudioUnitSetProperty(g_pMicUnit, kAudioOutputUnitProperty_SetInputCallback, kAudioUnitScope_Global, 0u, &stCb, sizeof(stCb))) ||
      (noErr != AudioUnitInitialize(g_pMicUnit)) || (noErr != AudioOutputUnitStart(g_pMicUnit))) {
    af__dispose_unit(&g_pMicUnit); g_bMicRunning = DM_FALSE; g_u32MicAccumCnt = 0u;
    return DM_FAILD;
  }
  g_u32MicAccumCnt = 0u; g_bMicRunning = DM_TRUE;
  return DM_SUCCESS;
}

int af_vw_mac_audio_play(dm_in const af_cli_aud_pcm_st *pstPcm) {
  if ((NULL == pstPcm) || (NULL == pstPcm->pi16Samples) || (0u == pstPcm->u32Frames)) { return DM_INVALID; }
  if (!atomic_load_explicit(&g_bAudioAccepting, memory_order_acquire)) { return DM_SUCCESS; }
  if (!atomic_load_explicit(&g_bOutRunning, memory_order_acquire)) {
    pthread_mutex_lock(&g_stAudMtx);
    if (atomic_load_explicit(&g_bAudioAccepting, memory_order_acquire)) { (void)af__ensure_out_unit_locked(); }
    pthread_mutex_unlock(&g_stAudMtx);
    if (!atomic_load_explicit(&g_bOutRunning, memory_order_acquire)) { return DM_SUCCESS; }
  }
  if (pstPcm->bDiscontinuity) { atomic_store_explicit(&g_bPlayPrimed, DM_FALSE, memory_order_release); }
  uint32 u32Smps = pstPcm->u32Frames * 2u;
  uint32 u32W = atomic_load_explicit(&g_u32PlayW, memory_order_relaxed);
  uint32 u32R = atomic_load_explicit(&g_u32PlayR, memory_order_acquire);
  if (((u32W - u32R) + u32Smps) > AF_MAC_PLAY_CAP) { return DM_SUCCESS; }
  for (uint32 i = 0u; i < pstPcm->u32Frames; i++) {
    int16 i16L = (2u == pstPcm->u8Channels) ? pstPcm->pi16Samples[i * 2u] : pstPcm->pi16Samples[i];
    int16 i16R = (2u == pstPcm->u8Channels) ? pstPcm->pi16Samples[(i * 2u) + 1u] : pstPcm->pi16Samples[i];
    g_ai16PlayRing[(u32W + (i * 2u)) & AF_MAC_PLAY_MASK] = i16L;
    g_ai16PlayRing[(u32W + (i * 2u) + 1u) & AF_MAC_PLAY_MASK] = i16R;
  }
  atomic_store_explicit(&g_u32PlayW, u32W + u32Smps, memory_order_release);
  return DM_SUCCESS;
}

int af_vw_mac_audio_mic_ctrl(dm_in bool_t bEnable, dm_in bool_t bLoopbackGuard) {
  int iRc = DM_SUCCESS;
  pthread_mutex_lock(&g_stAudMtx);
  if ((!bEnable) || bLoopbackGuard) { af__dispose_unit(&g_pMicUnit); g_bMicRunning = DM_FALSE; g_u32MicAccumCnt = 0u; }
  else { iRc = af__start_mic_locked(); }
  pthread_mutex_unlock(&g_stAudMtx);
  return iRc;
}

static bool_t af__ca_rebuild_output(void) {
  pthread_mutex_lock(&g_stAudMtx);
  if (!atomic_load_explicit(&g_bOutRunning, memory_order_acquire)) {
    pthread_mutex_unlock(&g_stAudMtx); return DM_TRUE;
  }
  af__dispose_unit(&g_pOutUnit);
  atomic_store_explicit(&g_bOutRunning, DM_FALSE, memory_order_release);
  atomic_store_explicit(&g_bPlayPrimed, DM_FALSE, memory_order_release);
  atomic_store(&g_u32PlayW, 0u); atomic_store(&g_u32PlayR, 0u);
  pthread_mutex_unlock(&g_stAudMtx);
  for (uint32 uTry = 0u; uTry < 3u; uTry++) {
    int iRc = DM_FAILD;
    if (uTry > 0u) { (void)usleep(200000u); }
    if (!atomic_load_explicit(&g_bAudioAccepting, memory_order_acquire)) { return DM_TRUE; }
    pthread_mutex_lock(&g_stAudMtx);
    if (atomic_load_explicit(&g_bAudioAccepting, memory_order_acquire)) { iRc = af__ensure_out_unit_locked(); }
    else { iRc = DM_SUCCESS; }
    pthread_mutex_unlock(&g_stAudMtx);
    if (DM_SUCCESS == iRc) { return DM_TRUE; }
  }
  return DM_FALSE;
}

static bool_t af__ca_rebuild_mic(void) {
  pthread_mutex_lock(&g_stAudMtx);
  if (!g_bMicRunning) { pthread_mutex_unlock(&g_stAudMtx); return DM_TRUE; }
  af__dispose_unit(&g_pMicUnit);
  g_bMicRunning = DM_FALSE; g_u32MicAccumCnt = 0u;
  pthread_mutex_unlock(&g_stAudMtx);
  for (uint32 uTry = 0u; uTry < 3u; uTry++) {
    int iRc = DM_FAILD;
    if (uTry > 0u) { (void)usleep(200000u); }
    if (!atomic_load_explicit(&g_bAudioAccepting, memory_order_acquire)) { return DM_TRUE; }
    pthread_mutex_lock(&g_stAudMtx);
    iRc = af__start_mic_locked();
    pthread_mutex_unlock(&g_stAudMtx);
    if (DM_SUCCESS == iRc) { return DM_TRUE; }
  }
  return DM_FALSE;
}

static OSStatus af__ca_route_listener(AudioObjectID uObjId, UInt32 uNumAddr,
                                      const AudioObjectPropertyAddress *pstAddrs, void *pvData) {
  bool_t bOutChg = DM_FALSE, bInChg = DM_FALSE;
  (void)uObjId; (void)pvData;
  for (UInt32 i = 0u; i < uNumAddr; i++) {
    if (kAudioHardwarePropertyDefaultOutputDevice == pstAddrs[i].mSelector) { bOutChg = DM_TRUE; }
    if (kAudioHardwarePropertyDefaultInputDevice == pstAddrs[i].mSelector) { bInChg = DM_TRUE; }
  }
  if ((nil == g_oAudHotplugQ) || ((!bOutChg) && (!bInChg))) { return noErr; }
  dispatch_async(g_oAudHotplugQ, ^{
    bool_t bOutLost = (bOutChg && (!af__ca_rebuild_output())) ? DM_TRUE : DM_FALSE;
    bool_t bMicLost = (bInChg && (!af__ca_rebuild_mic())) ? DM_TRUE : DM_FALSE;
    if (bOutLost || bMicLost) { af_client_on_audio_dev_changed(bOutLost, bMicLost); }
  });
  return noErr;
}

void af_vw_mac_media_set_display_sleep_inhibit(dm_in bool_t bEnable) {
  pthread_mutex_lock(&g_stAudMtx);
  if (bEnable && (!g_bSleepAsserted)) {
    IOReturn iRet = IOPMAssertionCreateWithName(
        kIOPMAssertionTypeNoDisplaySleep, kIOPMAssertionLevelOn,
        CFSTR("Afar Remote Stream"), &g_u32SleepAssertId);
    if (kIOReturnSuccess == iRet) { g_bSleepAsserted = DM_TRUE; }
  } else if ((!bEnable) && g_bSleepAsserted) {
    (void)IOPMAssertionRelease(g_u32SleepAssertId);
    g_u32SleepAssertId = 0u; g_bSleepAsserted = DM_FALSE;
  }
  pthread_mutex_unlock(&g_stAudMtx);
}

void af_vw_mac_media_stop_audio(void) {
  atomic_store_explicit(&g_bAudioAccepting, DM_FALSE, memory_order_release);
  pthread_mutex_lock(&g_stAudMtx);
  af__dispose_unit(&g_pMicUnit); af__dispose_unit(&g_pOutUnit);
  g_bMicRunning = DM_FALSE; atomic_store_explicit(&g_bOutRunning, DM_FALSE, memory_order_release);
  atomic_store_explicit(&g_bPlayPrimed, DM_FALSE, memory_order_release);
  g_u32MicAccumCnt = 0u; atomic_store(&g_u32PlayW, 0u); atomic_store(&g_u32PlayR, 0u);
  pthread_mutex_unlock(&g_stAudMtx);
}

void af_vw_mac_media_set_audio_accepting(dm_in bool_t bAccept) {
  atomic_store_explicit(&g_bAudioAccepting, bAccept ? DM_TRUE : DM_FALSE, memory_order_release);
  if (!bAccept) { af_vw_mac_media_stop_audio(); }
}
bool_t af_vw_mac_media_is_out_running(void) {
  return atomic_load_explicit(&g_bOutRunning, memory_order_acquire) ? DM_TRUE : DM_FALSE;
}
void af_vw_mac_media_init(void) {
  if (NULL == g_pPwrRunLoopSrc) {
    g_pPwrRunLoopSrc = IOPSNotificationCreateRunLoopSource(af__on_power_changed, NULL);
    if (NULL != g_pPwrRunLoopSrc) { CFRunLoopAddSource(CFRunLoopGetMain(), g_pPwrRunLoopSrc, kCFRunLoopCommonModes); }
  }
  if (nil == g_oAudHotplugQ) { g_oAudHotplugQ = dispatch_queue_create("com.afar.vw.mac.aud.hp", DISPATCH_QUEUE_SERIAL); }
  if (!g_bCaListenersReg) {
    AudioObjectPropertyAddress stOut = {kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    AudioObjectPropertyAddress stIn = {kAudioHardwarePropertyDefaultInputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    (void)AudioObjectAddPropertyListener(kAudioObjectSystemObject, &stOut, af__ca_route_listener, NULL);
    (void)AudioObjectAddPropertyListener(kAudioObjectSystemObject, &stIn, af__ca_route_listener, NULL);
    g_bCaListenersReg = DM_TRUE;
  }
  @autoreleasepool {
    NSNotificationCenter *oWsNc = [[NSWorkspace sharedWorkspace] notificationCenter];
    if (nil == g_oSleepObs) {
      g_oSleepObs = [oWsNc addObserverForName:NSWorkspaceWillSleepNotification object:nil queue:nil
                                   usingBlock:^(NSNotification *oN) { (void)oN; af_client_on_power_event(DM_TRUE); }];
    }
    if (nil == g_oWakeObs) {
      g_oWakeObs = [oWsNc addObserverForName:NSWorkspaceDidWakeNotification object:nil queue:nil
                                  usingBlock:^(NSNotification *oN) { (void)oN; af_client_on_power_event(DM_FALSE); }];
    }
  }
}
void af_vw_mac_media_fini(void) {
  af_vw_mac_media_set_display_sleep_inhibit(DM_FALSE);
  if (g_bCaListenersReg) {
    AudioObjectPropertyAddress stOut = {kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    AudioObjectPropertyAddress stIn = {kAudioHardwarePropertyDefaultInputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    (void)AudioObjectRemovePropertyListener(kAudioObjectSystemObject, &stOut, af__ca_route_listener, NULL);
    (void)AudioObjectRemovePropertyListener(kAudioObjectSystemObject, &stIn, af__ca_route_listener, NULL);
    g_bCaListenersReg = DM_FALSE;
  }
  @autoreleasepool {
    NSNotificationCenter *oWsNc = [[NSWorkspace sharedWorkspace] notificationCenter];
    if (nil != g_oSleepObs) { [oWsNc removeObserver:g_oSleepObs]; g_oSleepObs = nil; }
    if (nil != g_oWakeObs) { [oWsNc removeObserver:g_oWakeObs]; g_oWakeObs = nil; }
  }
  af_vw_mac_media_stop_audio();
  if (NULL != g_pPwrRunLoopSrc) {
    CFRunLoopRemoveSource(CFRunLoopGetMain(), g_pPwrRunLoopSrc, kCFRunLoopCommonModes);
    CFRelease(g_pPwrRunLoopSrc); g_pPwrRunLoopSrc = NULL;
  }
}
