/**
 ******************************************************************************
 * @file    AFBridgePairing.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AFBridge Bonjour 发现、PIN 配对、SSH 远程解锁、蓝牙键盘与生物识别业务分类。
 ******************************************************************************
 */

#include "af_ipad_core.h"

#include <mbedtls/platform_util.h>

#import "AFBridgeInternal.h"
#import <LocalAuthentication/LocalAuthentication.h>

static BOOL AFIsGenericHostPlaceholder(NSString *_Nullable name) {
  if (name.length == 0) {
    return YES;
  }
  NSString *trimmed = [name stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
  if (trimmed.length == 0) {
    return YES;
  }
  NSString *low = [trimmed lowercaseString];
  return ([low isEqualToString:@"电脑"] ||
          [low isEqualToString:@"computer"] ||
          [low isEqualToString:@"mac"]);
}

static BOOL AFAddrMatchesPaired(NSString *candidate, NSString *pairedAddr,
                                NSString *_Nullable pairedHost, uint16_t pairedPort) {
  if ([candidate isEqualToString:pairedAddr]) {
    return YES;
  }
  if (pairedHost.length == 0) {
    return NO;
  }
  NSString *candHost = nil;
  uint16_t candPort = 0;
  if (![AFClient parseAddr:candidate defaultPort:AF_DEFAULT_PORT host:&candHost port:&candPort]) {
    return NO;
  }
  return (candHost.length > 0 && candPort == pairedPort &&
          [candHost caseInsensitiveCompare:pairedHost] == NSOrderedSame);
}

static BOOL AFIsSameMachineForRepair(AFMacEntry *other, AFMacEntry *newEntry, NSString *pairedAddr) {
  if (other.fingerprint.length > 0 && newEntry.fingerprint.length > 0 &&
      [[other.fingerprint lowercaseString] isEqualToString:[newEntry.fingerprint lowercaseString]]) {
    return YES;
  }
  NSString *pairHost = nil;
  uint16_t pairPort = 0;
  (void)[AFClient parseAddr:pairedAddr defaultPort:AF_DEFAULT_PORT host:&pairHost port:&pairPort];
  for (NSString *oa in other.addrs) {
    if (AFAddrMatchesPaired(oa, pairedAddr, pairHost, pairPort)) {
      return YES;
    }
  }
  if (!AFIsGenericHostPlaceholder(newEntry.name) && other.name.length > 0) {
    NSCharacterSet *ws = [NSCharacterSet whitespaceAndNewlineCharacterSet];
    NSString *newNm = [newEntry.name stringByTrimmingCharactersInSet:ws];
    NSString *oldNm = [other.name stringByTrimmingCharactersInSet:ws];
    if ([newNm caseInsensitiveCompare:oldNm] == NSOrderedSame) {
      BOOL osConflict = (newEntry.hostOs.length > 0 && other.hostOs.length > 0 &&
                         ![newEntry.hostOs isEqualToString:other.hostOs]);
      if (!osConflict) {
        return YES;
      }
    }
  }
  return NO;
}

@implementation AFBridge (Pairing)

#pragma mark - Bonjour Discovery & PIN Pairing

- (NSDictionary<NSString *, NSArray<NSString *> *> *)_discoverFingerprintMap {
  NSArray<AFDiscoveredMac *> *found = [self.discover discoverWithTimeoutMs:self.discoverTimeoutMs];
  NSMutableDictionary<NSString *, NSArray<NSString *> *> *fpMap = [NSMutableDictionary dictionary];
  for (AFDiscoveredMac *mac in found) {
    AFClientResponse *info = [self.client requestMethod:@"GET" path:@"/info" addrs:mac.addrs
                                                  token:nil expectedFingerprint:nil jsonBody:nil
                                         connectTimeout:2000u readTimeout:2000u];
    if (info.clientError == AFClientErrNone && info.seenFingerprintHex.length == 64) {
      NSString *fp = [info.seenFingerprintHex lowercaseString];
      fpMap[fp] = info.winningAddr.length > 0 ? [self _promoteAddr:info.winningAddr existing:mac.addrs] : mac.addrs;
    }
  }
  return [fpMap copy];
}

- (NSDictionary<NSString *, id> *)_cmdDiscover {
  NSArray<AFDiscoveredMac *> *list = [self.discover discoverWithTimeoutMs:self.discoverTimeoutMs];
  NSMutableArray<NSDictionary *> *outList = [NSMutableArray arrayWithCapacity:list.count];
  for (AFDiscoveredMac *m in list) [outList addObject:[m toJSONDictionary]];
  return AFOkReply([outList copy]);
}

- (void)_inheritFromStaleEntry:(AFMacEntry *)oldEntry
                     intoEntry:(AFMacEntry *)newEntry
                    firstMatch:(BOOL)firstMatch {
  if (AFIsGenericHostPlaceholder(newEntry.name) && oldEntry.name.length > 0) {
    newEntry.name = oldEntry.name;
  }
  if (firstMatch) {
    if (oldEntry.mode.length > 0) {
      newEntry.mode = oldEntry.mode;
    }
    newEntry.micEnabled = oldEntry.micEnabled;
  }
  if ([newEntry.chroma444Src isEqualToString:kAFChroma444SrcAuto] &&
      ![oldEntry.chroma444Src isEqualToString:kAFChroma444SrcAuto]) {
    newEntry.chroma444 = oldEntry.chroma444;
    newEntry.chroma444Src = oldEntry.chroma444Src;
  }
  if (newEntry.user.length == 0 && oldEntry.user.length > 0) {
    newEntry.user = oldEntry.user;
  }
  if (!newEntry.filevault && oldEntry.filevault) {
    newEntry.filevault = YES;
  }
  if (newEntry.hostOs.length == 0 && oldEntry.hostOs.length > 0) {
    newEntry.hostOs = oldEntry.hostOs;
  }
  if (newEntry.sshHostKeys.count == 0 && oldEntry.sshHostKeys.count > 0) {
    newEntry.sshHostKeys = oldEntry.sshHostKeys;
  }
  NSString *newPwKey = [AFStore passwordKeyForId:newEntry.macId];
  if ([self.keychain secretForKey:newPwKey].length == 0) {
    NSString *oldPw = [self.keychain secretForKey:[AFStore passwordKeyForId:oldEntry.macId]];
    if (oldPw.length > 0) {
      (void)[self.keychain setSecret:oldPw forKey:newPwKey error:nil];
    }
  }
}

- (void)_cleanupStaleEntriesForNewEntry:(AFMacEntry *)newEntry pairedAddr:(NSString *)pairedAddr {
  NSMutableArray<AFMacEntry *> *staleList = [NSMutableArray array];
  for (AFMacEntry *other in [self.store allEntries]) {
    if ([other.macId isEqualToString:newEntry.macId]) {
      continue;
    }
    if (AFIsSameMachineForRepair(other, newEntry, pairedAddr)) {
      [staleList addObject:other];
    }
  }
  if (staleList.count == 0) {
    return;
  }
  [staleList sortUsingComparator:^NSComparisonResult(AFMacEntry *a, AFMacEntry *b) {
    if (a.lastUsed > b.lastUsed) {
      return NSOrderedAscending;
    }
    if (a.lastUsed < b.lastUsed) {
      return NSOrderedDescending;
    }
    return NSOrderedSame;
  }];
  NSMutableArray<NSString *> *mergedExisting = [NSMutableArray arrayWithArray:newEntry.addrs];
  for (AFMacEntry *oldEntry in staleList) {
    [mergedExisting addObjectsFromArray:oldEntry.addrs];
  }
  newEntry.addrs = [self _promoteAddr:pairedAddr existing:mergedExisting];

  NSString *newFp = [newEntry.fingerprint lowercaseString];
  for (NSUInteger i = 0; i < staleList.count; i++) {
    AFMacEntry *oldEntry = staleList[i];
    [self _inheritFromStaleEntry:oldEntry intoEntry:newEntry firstMatch:(i == 0)];
    BOOL sameFp = (oldEntry.fingerprint.length > 0 &&
                   [[oldEntry.fingerprint lowercaseString] isEqualToString:newFp]);
    if (sameFp) {
      NSString *oldTok = [self.keychain secretForKey:[AFStore tokenKeyForId:oldEntry.macId]];
      if (oldTok.length > 0) {
        (void)[self.client requestMethod:@"POST" path:@"/unpair" addrs:newEntry.addrs token:oldTok
                     expectedFingerprint:oldEntry.fingerprint jsonBody:@{}
                          connectTimeout:2000u readTimeout:2000u];
      }
    }
    [self.keychain deleteSecretForKey:[AFStore tokenKeyForId:oldEntry.macId]];
    [self.keychain deleteSecretForKey:[AFStore passwordKeyForId:oldEntry.macId]];
    [self.store removeEntryForId:oldEntry.macId];
  }
  [self.store upsertEntry:newEntry];
}

- (NSDictionary<NSString *, id> *)_commitPaired:(af_ipad_pair_ctx_st *)ctx addr:(NSString *)addr
                                          fpHex:(NSString *)fpHex finResp:(AFClientResponse *)finResp {
  NSDictionary *j = [finResp jsonObject];
  NSString *devId = [j isKindOfClass:[NSDictionary class]] ? AFOptStr(j, @"device_id") : nil;
  NSString *token = [j isKindOfClass:[NSDictionary class]] ? AFOptStr(j, @"token") : nil;
  NSString *sConfB64 = [j isKindOfClass:[NSDictionary class]] ? AFOptStr(j, @"s_confirm") : nil;
  NSData *sConf = sConfB64 ? [[NSData alloc] initWithBase64EncodedString:sConfB64 options:0] : nil;
  if (devId.length == 0 || token.length == 0 || sConf.length != 32 ||
      !af_ipad_pair_verify_s(ctx, (const uint8_t *)sConf.bytes)) {
    return AFErrReply(@"mitm", AFLoc(@"服务端身份校验失败", @"Server identity verification failed"));
  }
  if (![self.keychain setSecret:token forKey:[AFStore tokenKeyForId:devId] error:nil]) {
    return AFErrReply(@"internal", AFLoc(@"保存配对令牌到钥匙串失败", @"Failed to save pairing token to Keychain"));
  }
  AFMacEntry *entry = [[AFMacEntry alloc] init];
  entry.macId = devId;
  entry.name = AFLoc(@"电脑", @"Computer");
  entry.addrs = @[addr];
  entry.fingerprint = [fpHex lowercaseString];
  entry.lastUsed = [self _nowSec];
  [self.store upsertEntry:entry];
  AFClientResponse *st = [self _reqEntry:entry method:@"GET" path:@"/status" body:nil readMs:3000u];
  if (st.clientError == AFClientErrNone && st.httpStatus == 200 &&
      [[st jsonObject] isKindOfClass:[NSDictionary class]]) {
    [self _syncEntry:entry fromStatus:(NSDictionary *)[st jsonObject]];
  }
  [self _cleanupStaleEntriesForNewEntry:entry pairedAddr:addr];
  return AFOkReply([self _cardFromResponse:st entry:entry]);
}

- (NSDictionary<NSString *, id> *)_finishPairStep2:(af_ipad_pair_ctx_st *)ctx addr:(NSString *)addr
                                         startResp:(AFClientResponse *)startResp {
  NSDictionary *j = [startResp jsonObject];
  NSString *pairId = [j isKindOfClass:[NSDictionary class]] ? AFOptStr(j, @"pair_id") : nil;
  NSData *sR1 = AFOptStr(j, @"s_r1") ? [[NSData alloc] initWithBase64EncodedString:AFOptStr(j, @"s_r1") options:0] : nil;
  NSData *sR2 = AFOptStr(j, @"s_r2") ? [[NSData alloc] initWithBase64EncodedString:AFOptStr(j, @"s_r2") options:0] : nil;
  if (pairId.length == 0 || sR1.length == 0 || sR2.length == 0 ||
      startResp.seenFingerprintBytes.length != 32) {
    return AFErrReply(@"internal", AFLoc(@"配对响应异常", @"Invalid pairing response"));
  }
  uint8_t cR2[AF_IPAD_PAIR_BUF_MAX] = {0}, confirmC[32] = {0};
  size_t cR2Len = sizeof(cR2);
  int rc = af_ipad_pair_step2(ctx, (const uint8_t *)startResp.seenFingerprintBytes.bytes,
                              (const uint8_t *)sR1.bytes, sR1.length,
                              (const uint8_t *)sR2.bytes, sR2.length, cR2, &cR2Len, confirmC);
  if (rc != 0) {
    mbedtls_platform_zeroize(cR2, sizeof(cR2));
    mbedtls_platform_zeroize(confirmC, sizeof(confirmC));
    return AFErrReply(@"wrong_code", AFLoc(@"配对校验失败", @"Pairing verification failed"));
  }
  NSDictionary *finReq = @{
    @"pair_id": pairId,
    @"c_r2": [[NSData dataWithBytes:cR2 length:cR2Len] base64EncodedStringWithOptions:0],
    @"c_confirm": [[NSData dataWithBytes:confirmC length:32] base64EncodedStringWithOptions:0],
  };
  mbedtls_platform_zeroize(cR2, sizeof(cR2));
  mbedtls_platform_zeroize(confirmC, sizeof(confirmC));
  AFClientResponse *finResp = [self.client requestMethod:@"POST" path:@"/pair/finish" addrs:@[addr]
                                                   token:nil
                                     expectedFingerprint:startResp.seenFingerprintHex
                                                jsonBody:finReq connectTimeout:5000u readTimeout:10000u];
  if (finResp.clientError != AFClientErrNone || finResp.httpStatus != 200) {
    return AFHttpErrReply(finResp, AFLoc(@"配对失败", @"Pairing failed"));
  }
  return [self _commitPaired:ctx addr:addr fpHex:startResp.seenFingerprintHex finResp:finResp];
}

- (NSDictionary<NSString *, id> *)_cmdPair:(NSDictionary<NSString *, id> *)args {
  NSString *host = nil;
  uint16_t port = 0;
  if (![AFClient parseAddr:AFOptStr(args, @"addr") ?: @"" defaultPort:AF_DEFAULT_PORT host:&host port:&port]) {
    return AFErrReply(@"bad_request", AFLoc(@"地址格式不对", @"Invalid address format"));
  }
  NSString *normAddr = [AFClient formatHost:host port:port];
  af_ipad_pair_ctx_st *ctx = af_ipad_pair_new((AFOptStr(args, @"code") ?: @"").UTF8String);
  if (ctx == NULL) return AFErrReply(@"bad_request", AFLoc(@"请输入 6 位数字配对码", @"Please enter the 6-digit pairing code"));

  uint8_t cR1[AF_IPAD_PAIR_BUF_MAX] = {0};
  size_t cR1Len = sizeof(cR1);
  if (af_ipad_pair_step1(ctx, cR1, &cR1Len) != 0) {
    af_ipad_pair_free(ctx);
    return AFErrReply(@"internal", AFLoc(@"配对初始化失败", @"Failed to initialize pairing"));
  }
  NSDictionary *body = @{
    @"v": @2,
    @"device_name": [self _deviceName],
    @"c_r1": [[NSData dataWithBytes:cR1 length:cR1Len] base64EncodedStringWithOptions:0],
  };
  mbedtls_platform_zeroize(cR1, sizeof(cR1));
  AFClientResponse *startResp = [self.client requestMethod:@"POST" path:@"/pair/start" addrs:@[normAddr]
                                                     token:nil expectedFingerprint:nil jsonBody:body
                                            connectTimeout:5000u readTimeout:10000u];
  NSDictionary<NSString *, id> *res =
      (startResp.clientError != AFClientErrNone || startResp.httpStatus != 200)
          ? AFHttpErrReply(startResp, AFLoc(@"无法开始配对", @"Unable to start pairing"))
          : [self _finishPairStep2:ctx addr:normAddr startResp:startResp];
  af_ipad_pair_free(ctx);
  return res;
}

#pragma mark - Bluetooth Keyboards & Remote Unlock

- (NSDictionary<NSString *, id> *)_cmdSetPassword:(NSDictionary<NSString *, id> *)args {
  NSString *macId = AFOptStr(args, @"id");
  NSString *pw = AFOptStr(args, @"password");
  if (pw.length == 0) return AFErrReply(@"bad_request", AFLoc(@"密码不能为空", @"Password cannot be empty"));
  AFMacEntry *e = [self.store entryForId:macId];
  if (!e) return AFErrReply(@"not_found", AFLoc(@"找不到这台设备", @"Device not found"));
  AFClientResponse *r = [self _reqEntry:e method:@"POST" path:@"/password"
                                   body:@{@"password": pw} readMs:15000u];
  if (r.clientError != AFClientErrNone || r.httpStatus != 200) {
    return AFHttpErrReply(r, AFLoc(@"密码验证失败", @"Password verification failed"));
  }
  [self _promoteIfNeeded:e winningAddr:r.winningAddr];
  if (![self.keychain setSecret:pw forKey:[AFStore passwordKeyForId:macId] error:nil]) {
    return AFErrReply(@"internal", AFLoc(@"保存密码到钥匙串失败", @"Failed to save password to Keychain"));
  }
  return AFOkReply(nil);
}

- (NSDictionary<NSString *, id> *)_cmdKeyboards:(NSDictionary<NSString *, id> *)args {
  AFMacEntry *e = [self.store entryForId:AFOptStr(args, @"id")];
  if (!e) return AFErrReply(@"not_found", AFLoc(@"找不到这台设备", @"Device not found"));
  AFClientResponse *r = [self _reqEntry:e method:@"GET" path:@"/keyboards" body:nil readMs:15000u];
  if (r.clientError != AFClientErrNone || r.httpStatus != 200) return AFHttpErrReply(r, AFLoc(@"获取蓝牙键盘失败", @"Failed to fetch Bluetooth keyboards"));
  [self _promoteIfNeeded:e winningAddr:r.winningAddr];
  id list = [r jsonObject];
  return AFOkReply([list isKindOfClass:[NSArray class]] ? list : @[]);
}

- (NSDictionary<NSString *, id> *)_cmdKeyboard:(NSDictionary<NSString *, id> *)args {
  NSString *action = AFOptStr(args, @"action");
  if (action.length == 0) return AFErrReply(@"bad_request", AFLoc(@"缺少 action", @"Missing action"));
  NSMutableDictionary *body = [NSMutableDictionary dictionaryWithObject:action forKey:@"action"];
  if (AFOptStr(args, @"address") != nil) body[@"address"] = AFOptStr(args, @"address");
  if ([args[@"auto"] isKindOfClass:[NSNumber class]]) body[@"auto"] = args[@"auto"];
  return [self _cmdSimplePost:@"/keyboard" args:args body:body];
}

- (af_unlock_err_et)_runSshUnlockHost:(NSString *)host user:(NSString *)user
                             password:(NSString *)pw pinnedKeys:(NSArray<NSString *> *)keys
                                stage:(af_unlock_stage_et *)stageOut errMsg:(NSString **)errOut {
  if (self.sshUnlockProvider) {
    return self.sshUnlockProvider(host, self.sshPort, user, pw, keys, stageOut, errOut);
  }
  const char **cKeys = (keys.count > 0) ? (const char **)calloc(keys.count, sizeof(const char *)) : NULL;
  if (keys.count > 0 && cKeys == NULL) {
    if (errOut != NULL) *errOut = AFLoc(@"内存不足", @"Out of memory");
    return AF_UNLOCK_ERR_OTHER;
  }
  for (NSUInteger i = 0; i < keys.count; i++) cKeys[i] = keys[i].UTF8String;
  char errBuf[256] = {0};
  af_unlock_err_et rc = af_ipad_ssh_unlock(host.UTF8String, self.sshPort, user.UTF8String,
                                           pw.UTF8String, cKeys, (size_t)keys.count,
                                           stageOut, errBuf, sizeof(errBuf));
  free(cKeys);
  if (errOut != NULL && errBuf[0] != '\0') *errOut = [NSString stringWithUTF8String:errBuf];
  return rc;
}

- (NSDictionary<NSString *, id> *)_unlockLinuxEntry:(AFMacEntry *)e
                                               args:(NSDictionary<NSString *, id> *)args {
  NSString *macId = e.macId;
  NSString *supplied = AFOptStr(args, @"password");
  BOOL hasNewPw = (supplied.length > 0);
  NSString *pw = hasNewPw ? supplied : [self.keychain secretForKey:[AFStore passwordKeyForId:macId]];
  if (pw.length == 0) {
    return AFErrReply(@"no_password",
                      AFLoc(@"还没保存这台电脑的登录密码", @"Login password is not saved for this computer"));
  }
  AFClientResponse *r = [self _reqEntry:e method:@"POST" path:@"/unlock"
                                   body:@{@"password": pw} readMs:15000u];
  if (r.clientError == AFClientErrNone && r.httpStatus == 200) {
    [self _promoteIfNeeded:e winningAddr:r.winningAddr];
    if (hasNewPw) {
      (void)[self.keychain setSecret:pw forKey:[AFStore passwordKeyForId:macId] error:nil];
    }
    return AFOkReply(@{
      @"stage": @"started",
      @"message": AFLoc(@"已发送解锁请求，正在恢复桌面", @"Unlock sent, resuming desktop"),
    });
  }
  if (r.clientError == AFClientErrNone) {
    id obj = [r jsonObject];
    NSString *code = [obj isKindOfClass:[NSDictionary class]] ? AFOptStr((NSDictionary *)obj, @"code") : nil;
    if (r.httpStatus == 403 || [code isEqualToString:@"wrong_password"]) {
      return AFErrReply(@"wrong_password", AFLoc(@"密码不对", @"Incorrect password"));
    }
  }
  return AFHttpErrReply(r, AFLoc(@"远程解锁失败", @"Remote unlock failed"));
}

- (NSDictionary<NSString *, id> *)_cmdUnlock:(NSDictionary<NSString *, id> *)args {
  NSString *macId = AFOptStr(args, @"id");
  AFMacEntry *e = [self.store entryForId:macId];
  if (!e) {
    return AFErrReply(@"not_found", AFLoc(@"找不到这台设备", @"Device not found"));
  }
  BOOL isLinux = [[e.hostOs lowercaseString] isEqualToString:@"linux"];
  if (!isLinux && e.hostOs.length == 0 && ![e canRemoteUnlock]) {
    AFClientResponse *probe = [self _reqEntry:e method:@"GET" path:@"/status" body:nil readMs:2000u];
    if (probe.clientError == AFClientErrNone && probe.httpStatus == 200 &&
        [[probe jsonObject] isKindOfClass:[NSDictionary class]]) {
      [self _syncEntry:e fromStatus:(NSDictionary *)[probe jsonObject]];
      isLinux = [[e.hostOs lowercaseString] isEqualToString:@"linux"];
    }
  }
  if (isLinux) {
    return [self _unlockLinuxEntry:e args:args];
  }
  if (![e canRemoteUnlock]) {
    return AFErrReply(@"not_ready", AFLoc(@"还没记下远程解锁信息，请先在电脑上解锁并让 Afar 在线一次",
                                          @"Remote unlock info not saved yet — unlock your computer once while Afar is online"));
  }
  NSString *supplied = AFOptStr(args, @"password");
  BOOL hasNewPw = (supplied.length > 0);
  NSString *pw = hasNewPw ? supplied : [self.keychain secretForKey:[AFStore passwordKeyForId:macId]];
  if (pw.length == 0) return AFErrReply(@"no_password", AFLoc(@"还没保存这台电脑的登录密码", @"Login password is not saved for this computer"));

  af_unlock_err_et lastErr = AF_UNLOCK_ERR_UNREACHABLE;
  NSString *lastMsg = AFLoc(@"连不上这台电脑的远程登录服务", @"Could not reach Remote Login on this computer");
  for (NSString *addr in e.addrs) {
    NSString *host = nil;
    uint16_t ignoredPort = 0;
    if (![AFClient parseAddr:addr defaultPort:AF_DEFAULT_PORT host:&host port:&ignoredPort] || host.length == 0) continue;
    af_unlock_stage_et stage = AF_UNLOCK_DROPPED;
    NSString *errMsg = nil;
    af_unlock_err_et rc = [self _runSshUnlockHost:host user:e.user password:pw
                                       pinnedKeys:e.sshHostKeys stage:&stage errMsg:&errMsg];
    if (rc == AF_UNLOCK_OK) {
      [self _promoteIfNeeded:e winningAddr:addr];
      if (stage != AF_UNLOCK_DROPPED && hasNewPw) {
        (void)[self.keychain setSecret:pw forKey:[AFStore passwordKeyForId:macId] error:nil];
      }
      if (stage == AF_UNLOCK_UNLOCKED || stage == AF_UNLOCK_NEEDS_LOGIN) {
        uint64_t nowTs = [self _nowSec];
        e.awaitingLoginSince = nowTs;
        [self.store updateEntryForId:macId block:^(AFMacEntry *live) { live.awaitingLoginSince = nowTs; }];
      }
      return AFOkReply(@{
        @"stage": [NSString stringWithUTF8String:af_ipad_unlock_stage_str(stage)],
        @"message": [NSString stringWithUTF8String:af_ipad_unlock_stage_msg(stage)],
      });
    }
    if (rc == AF_UNLOCK_ERR_WRONG_PW) {
      return AFErrReply(@"wrong_password", errMsg ?: AFLoc(@"密码不对", @"Incorrect password"));
    }
    if (rc == AF_UNLOCK_ERR_HOST_KEY || lastErr == AF_UNLOCK_ERR_UNREACHABLE) {
      lastErr = rc;
      if (errMsg.length > 0) lastMsg = errMsg;
    }
  }
  return AFErrReply([NSString stringWithUTF8String:af_ipad_unlock_err_code(lastErr)], lastMsg);
}

- (void)_handleBiometric:(NSDictionary<NSString *, id> *)args
              completion:(void (^)(NSDictionary<NSString *, id> *reply))completion {
  NSString *reason = AFOptStr(args, @"reason") ?: AFLoc(@"验证你的身份", @"Authenticate to continue");
  if (self.biometricProvider) {
    self.biometricProvider(reason, ^(BOOL allowed, NSString *code, NSString *msg) {
      completion(allowed ? AFOkReply(nil) : AFErrReply(code ?: @"biometric_cancelled", msg ?: AFLoc(@"已取消", @"Cancelled")));
    });
    return;
  }
  LAContext *ctx = [[LAContext alloc] init];
  if (AFOptStr(args, @"cancelTitle").length > 0) ctx.localizedCancelTitle = AFOptStr(args, @"cancelTitle");
  NSError *canErr = nil;
  if (![ctx canEvaluatePolicy:LAPolicyDeviceOwnerAuthentication error:&canErr]) {
    completion(AFOkReply(nil));
    return;
  }
  [ctx evaluatePolicy:LAPolicyDeviceOwnerAuthentication localizedReason:reason
                reply:^(BOOL ok, NSError *err) {
                  completion(ok ? AFOkReply(nil)
                                : AFErrReply(@"biometric_cancelled", err.localizedDescription ?: AFLoc(@"已取消", @"Cancelled")));
                }];
}

@end
