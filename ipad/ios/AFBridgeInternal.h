/**
 ******************************************************************************
 * @file    AFBridgeInternal.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AFBridge 各业务域分类共享内部扩展与辅助函数（无 UIKit 依赖）。
 ******************************************************************************
 */

#ifndef AF_BRIDGE_INTERNAL_H
#define AF_BRIDGE_INTERNAL_H

#import "AFBridge.h"

NS_ASSUME_NONNULL_BEGIN

static inline NSString *AFLoc(NSString *zh, NSString *en) {
  return AFStreamUseChinese() ? zh : en;
}

static inline NSDictionary<NSString *, id> *AFOkReply(id _Nullable data) {
  return @{@"ok": @YES, @"data": data ?: [NSNull null]};
}

static inline NSDictionary<NSString *, id> *AFErrReply(NSString *code, NSString *message) {
  return @{
    @"ok": @NO,
    @"err": @{
      @"code": code.length > 0 ? code : @"internal",
      @"message": message.length > 0 ? message : AFLoc(@"未知错误", @"Unknown error"),
    },
  };
}

static inline NSString *_Nullable AFOptStr(NSDictionary<NSString *, id> *d, NSString *k) {
  id v = d[k];
  return [v isKindOfClass:[NSString class]] ? (NSString *)v : nil;
}

static inline BOOL AFOptBool(NSDictionary<NSString *, id> *d, NSString *k, BOOL def) {
  id v = d[k];
  return [v isKindOfClass:[NSNumber class]] ? [(NSNumber *)v boolValue] : def;
}

static inline uint16_t AFOptUInt16(NSDictionary<NSString *, id> *d, NSString *k, uint16_t def) {
  id v = d[k];
  if (![v isKindOfClass:[NSNumber class]]) return def;
  long long n = [(NSNumber *)v longLongValue];
  return (n >= 0 && n <= 65535) ? (uint16_t)n : def;
}

static inline NSDictionary<NSString *, id> *AFHttpErrReply(AFClientResponse *resp,
                                                           NSString *_Nullable fallback) {
  if (resp.clientError != AFClientErrNone) {
    return AFErrReply(@"offline", resp.errorMessage ?: (fallback ?: AFLoc(@"连不上这台电脑", @"Could not reach this computer")));
  }
  id obj = [resp jsonObject];
  if ([obj isKindOfClass:[NSDictionary class]]) {
    NSDictionary *d = (NSDictionary *)obj;
    NSString *code = AFOptStr(d, @"code");
    NSString *msg = AFOptStr(d, @"error") ?: AFOptStr(d, @"message");
    if (code.length > 0 || msg.length > 0) {
      return AFErrReply(code ?: @"internal", msg ?: (fallback ?: AFLoc(@"请求失败", @"Request failed")));
    }
  }
  if (resp.httpStatus == 400) return AFErrReply(@"bad_request", fallback ?: AFLoc(@"请求参数不对", @"Invalid request parameters"));
  if (resp.httpStatus == 401) return AFErrReply(@"unauthorized", AFLoc(@"配对已失效，请重新配对", @"Pairing expired — please pair again"));
  if (resp.httpStatus == 403) return AFErrReply(@"forbidden", AFLoc(@"无权操作其他设备的显示会话", @"Not authorized to control another device's display session"));
  if (resp.httpStatus == 409) return AFErrReply(@"conflict", fallback ?: AFLoc(@"当前状态冲突，请稍后重试", @"State conflict — please try again shortly"));
  if (resp.httpStatus == 426) return AFErrReply(@"upgrade_required", AFLoc(@"请升级 Afar 后再试", @"Please update Afar and try again"));
  if (resp.httpStatus == 503) return AFErrReply(@"draining", AFLoc(@"主机端正在退出，请稍后重试", @"Host is shutting down — please try again shortly"));
  return AFErrReply(@"internal", fallback ?: AFLoc(@"请求失败", @"Request failed"));
}

static inline NSString *AFEntryCardMode(AFMacEntry *e,
                                        NSDictionary<NSString *, id> *_Nullable status) {
  if (status != nil) {
    NSString *os = [AFOptStr(status, @"host_os") lowercaseString];
    if ([os isEqualToString:@"windows"] || [os isEqualToString:@"linux"]) {
      return @"daily";
    }
    id caps = status[@"capabilities"];
    if ([caps isKindOfClass:[NSDictionary class]] && !AFOptBool(caps, @"sidecar", YES)) {
      return @"daily";
    }
  }
  return [e.mode isEqualToString:@"prodraw"] ? @"prodraw" : @"daily";
}

@interface AFBridge ()

@property (nonatomic, strong, readonly) dispatch_queue_t workQueue;

- (AFClientResponse *)_reqEntry:(AFMacEntry *)e
                         method:(NSString *)m
                           path:(NSString *)p
                           body:(nullable NSDictionary *)b
                         readMs:(uint32_t)readMs;
- (NSDictionary<NSString *, id> *)_cmdSimplePost:(NSString *)path
                                            args:(NSDictionary<NSString *, id> *)args
                                            body:(NSDictionary<NSString *, id> *)body;
- (NSDictionary<NSString *, id> *)_cardFromResponse:(AFClientResponse *)resp entry:(AFMacEntry *)e;
- (NSArray<NSString *> *)_promoteAddr:(NSString *)primary existing:(NSArray<NSString *> *)existing;
- (NSString *)_deviceName;
- (void)_setDirectStreamActive:(BOOL)active;
- (uint64_t)_currentDirectStreamGen;
- (uint64_t)_advanceDirectStreamGen;
- (uint64_t)_currentDirectSwitchSeq;
- (uint64_t)_advanceDirectSwitchSeq;
- (uint64_t)_nowSec;
- (void)_promoteIfNeeded:(AFMacEntry *)entry winningAddr:(nullable NSString *)winningAddr;
- (void)_syncEntry:(AFMacEntry *)e fromStatus:(NSDictionary<NSString *, id> *)st;
- (void)_noteSuccessfulSessionForReview:(BOOL)allowPrompt;
- (void)_maybePromptForReview;
- (void)_recordActiveSidecarMacId:(NSString *)macId;
- (void)_removeActiveSidecarMacId:(NSString *)macId withGrace:(BOOL)withGrace;
- (void)_disconnectOtherActiveSidecarMacsExcept:(nullable NSString *)keepMacId;

@end

@interface AFBridge (Pairing)

- (NSDictionary<NSString *, NSArray<NSString *> *> *)_discoverFingerprintMap;
- (NSDictionary<NSString *, id> *)_cmdDiscover;
- (NSDictionary<NSString *, id> *)_cmdPair:(NSDictionary<NSString *, id> *)args;
- (NSDictionary<NSString *, id> *)_cmdSetPassword:(NSDictionary<NSString *, id> *)args;
- (NSDictionary<NSString *, id> *)_cmdKeyboards:(NSDictionary<NSString *, id> *)args;
- (NSDictionary<NSString *, id> *)_cmdKeyboard:(NSDictionary<NSString *, id> *)args;
- (NSDictionary<NSString *, id> *)_cmdUnlock:(NSDictionary<NSString *, id> *)args;
- (void)_handleBiometric:(NSDictionary<NSString *, id> *)args
              completion:(void (^)(NSDictionary<NSString *, id> *reply))completion;

@end

@interface AFBridge (Display)

- (NSDictionary<NSString *, id> *)_cardDictForEntry:(AFMacEntry *)e
                                              state:(af_ipad_card_state_et)st
                                             reason:(NSString *)rsn
                                             detail:(NSString *)det
                                             status:(nullable NSDictionary<NSString *, id> *)s;
- (NSDictionary<NSString *, id> *)_cmdGetDisplays:(NSDictionary<NSString *, id> *)args;
- (NSDictionary<NSString *, id> *)_cmdApplyDisplayLayout:(NSDictionary<NSString *, id> *)args;
- (NSDictionary<NSString *, id> *)_cmdReorderCards:(NSDictionary<NSString *, id> *)args;
- (NSDictionary<NSString *, id> *)_cmdSetMacMic:(NSDictionary<NSString *, id> *)args;
- (void)_fetchSwitchDevicesFromMacId:(NSString *)currentId
                               useZh:(BOOL)useZh
                          completion:(AFSwitchDeviceListBlock)completion;
- (void)_attachLegacyDisplayCallbacks:(AFStreamDisplayCallbacks *)cbs
                             forMacId:(NSString *)macId;
- (void)_syncClipboardPng:(NSData *)pngData
                 forMacId:(NSString *)macId
               completion:(void (^)(BOOL ok, NSString *_Nullable errMsg))completion;

@end

@interface AFBridge (Direct)

- (AFClientResponse *)_reqDirectEntry:(AFMacEntry *)e
                               method:(NSString *)method
                                 path:(NSString *)p
                                 body:(nullable NSDictionary *)b
                               readMs:(uint32_t)readMs;
- (NSDictionary<NSString *, id> *)_cmdListMacs;
- (NSDictionary<NSString *, id> *)_cmdGetGlobalMode;
- (NSDictionary<NSString *, id> *)_cmdSetGlobalMode:(NSDictionary<NSString *, id> *)args;
- (NSDictionary<NSString *, id> *)_cmdSetMacMode:(NSDictionary<NSString *, id> *)args;
- (NSDictionary<NSString *, id> *)_cmdSetMacChroma444:(NSDictionary<NSString *, id> *)args;
- (void)_cacheWiredAddrsFromStatus:(NSDictionary<NSString *, id> *)status forMacId:(NSString *)macId;
- (nullable AFStreamSessionConfig *)_negotiateDirectForEntry:(AFMacEntry *)e
                                                        args:(NSDictionary<NSString *, id> *)args
                                                   usedWired:(nullable BOOL *)usedWiredOut
                                                  probeRttMs:(nullable double *)probeRttMsOut
                                                      errOut:(NSDictionary<NSString *, id> *_Nullable *_Nonnull)errOut;

@end

@interface AFBridge (DirectSession)

- (NSDictionary<NSString *, id> *)_cmdDirectStart:(NSDictionary<NSString *, id> *)args;
- (void)_postDirectAsync:(NSString *)macId path:(NSString *)path readMs:(uint32_t)readMs;
- (nullable NSString *)_teardownMinimizedStreamForMacId:(nullable NSString *)macId sendStop:(BOOL)sendStop;
- (BOOL)_teardownMinimizedStreamBeforeConnectEntry:(AFMacEntry *)e;
- (AFClientResponse *)_postConnectEntry:(AFMacEntry *)e
                                   body:(NSDictionary *)req
                      retryOnStreamBusy:(BOOL)retryBusy;
- (void)_teardownMinimizedStreamBeforeDirectStartMacId:(NSString *)macId takeover:(BOOL)takeover;

@end

NS_ASSUME_NONNULL_END

#endif /* AF_BRIDGE_INTERNAL_H */
