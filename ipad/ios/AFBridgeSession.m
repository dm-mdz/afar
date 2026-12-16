/**
 ******************************************************************************
 * @file    AFBridgeSession.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AFBridge 直连会话呈现、最小化保活托管、切设备与 4:2:0 降级重试分类。
 ******************************************************************************
 */

#import "AFBridgeInternal.h"
#if TARGET_OS_IPHONE
#import <UIKit/UIKit.h>
#endif

static void AFParseHostCapsFromStatus(NSDictionary *st, BOOL *supScOut, BOOL *supVdOut, BOOL *natTouchOut) {
  BOOL supSc = YES;
  NSString *os = [AFOptStr(st, @"host_os") lowercaseString];
  id caps = st[@"capabilities"];
  BOOL isCaps = [caps isKindOfClass:[NSDictionary class]];
  if ([os isEqualToString:@"windows"] || [os isEqualToString:@"linux"] ||
      (isCaps && !AFOptBool(caps, @"sidecar", YES))) {
    supSc = NO;
  }
  BOOL supVd = (isCaps && [caps[@"virtual_display"] isKindOfClass:[NSNumber class]])
                   ? [caps[@"virtual_display"] boolValue] : supSc;
  BOOL natTouch = isCaps && AFOptBool(caps, @"native_touch", NO);
  if (supScOut != NULL) { *supScOut = supSc; }
  if (supVdOut != NULL) { *supVdOut = supVd; }
  if (natTouchOut != NULL) { *natTouchOut = natTouch; }
}

@implementation AFBridge (DirectSession)

- (void)_postDirectAsync:(NSString *)macId path:(NSString *)path readMs:(uint32_t)readMs {
#if TARGET_OS_IPHONE
  __block UIBackgroundTaskIdentifier bgTask = UIBackgroundTaskInvalid;
  __block BOOL finished = NO;
  void (^endBgOnMain)(void) = ^{
    finished = YES;
    if (bgTask != UIBackgroundTaskInvalid) {
      UIBackgroundTaskIdentifier tid = bgTask;
      bgTask = UIBackgroundTaskInvalid;
      [[UIApplication sharedApplication] endBackgroundTask:tid];
    }
  };
  void (^beginBgOnMain)(void) = ^{
    if (finished) return;
    bgTask = [[UIApplication sharedApplication] beginBackgroundTaskWithName:@"afar.direct.ctl"
                                                          expirationHandler:endBgOnMain];
  };
  if ([NSThread isMainThread]) beginBgOnMain();
  else dispatch_async(dispatch_get_main_queue(), beginBgOnMain);
#endif
  dispatch_async(self.workQueue, ^{
    AFMacEntry *cur = [self.store entryForId:macId];
    if (cur != nil) (void)[self _reqDirectEntry:cur method:@"POST" path:path body:@{} readMs:readMs];
#if TARGET_OS_IPHONE
    dispatch_async(dispatch_get_main_queue(), endBgOnMain);
#endif
  });
}

#pragma mark - Minimized Stream Keepalive Coordination

- (nullable NSString *)_teardownMinimizedStreamForMacId:(nullable NSString *)macId sendStop:(BOOL)sendStop {
  AFStreamTeardownMinimizedProvider teardown = self.streamTeardownMinimizedProvider;
  return (teardown != nil) ? teardown(macId, sendStop) : nil;
}

- (BOOL)_teardownMinimizedStreamBeforeConnectEntry:(AFMacEntry *)e {
  NSString *sameClosed = [self _teardownMinimizedStreamForMacId:e.macId sendStop:NO];
  if (sameClosed.length > 0) {
    (void)[self _reqEntry:e method:@"POST" path:@"/direct/stop" body:@{} readMs:5000u];
    return YES;
  }
  (void)[self _teardownMinimizedStreamForMacId:nil sendStop:YES];
  return NO;
}

- (AFClientResponse *)_postConnectEntry:(AFMacEntry *)e
                                   body:(NSDictionary *)req
                      retryOnStreamBusy:(BOOL)retryBusy {
  AFClientResponse *r = [self _reqEntry:e method:@"POST" path:@"/connect" body:req readMs:10000u];
  for (int attempt = 0; retryBusy && attempt < 5; attempt++) {
    if (r.clientError != AFClientErrNone || r.httpStatus != 409) break;
    id eo = [r jsonObject];
    if (![eo isKindOfClass:[NSDictionary class]] ||
        ![AFOptStr((NSDictionary *)eo, @"code") isEqualToString:@"stream_busy"]) {
      break;
    }
    [NSThread sleepForTimeInterval:0.15];
    r = [self _reqEntry:e method:@"POST" path:@"/connect" body:req readMs:10000u];
  }
  return r;
}

- (void)_teardownMinimizedStreamBeforeDirectStartMacId:(NSString *)macId takeover:(BOOL)takeover {
  if (takeover) {
    NSString *sameClosed = [self _teardownMinimizedStreamForMacId:macId sendStop:NO];
    if (sameClosed.length > 0) return;
  }
  (void)[self _teardownMinimizedStreamForMacId:nil sendStop:YES];
}

#pragma mark - Presentation, 4:2:0 Fallback & Device Switching

- (void)_retryDirectFallback420:(NSDictionary<NSString *, id> *)retryArgs
                   attemptsLeft:(int)attemptsLeft
                        origMsg:(nullable NSString *)origMsg {
  NSDictionary *res = [self _cmdDirectStart:retryArgs];
  if ([res[@"ok"] boolValue]) return;
  NSDictionary *ed = [res[@"err"] isKindOfClass:[NSDictionary class]] ? res[@"err"] : @{};
  NSString *code = AFOptStr(ed, @"code") ?: @"";
  if ([code isEqualToString:@"stream_stopping"] && attemptsLeft > 0) {
    __weak AFBridge *weakSelf = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(250 * NSEC_PER_MSEC)),
                   self.workQueue, ^{
                     [weakSelf _retryDirectFallback420:retryArgs attemptsLeft:(attemptsLeft - 1) origMsg:origMsg];
                   });
    return;
  }
  if (self.onDirectStreamEnded) {
    self.onDirectStreamEnded(AFOptStr(retryArgs, @"id") ?: @"", AFStreamExitError, AFOptStr(ed, @"message") ?: origMsg);
  }
}

- (AFStreamDisplayCallbacks *)_makeDisplayCallbacksForMacId:(NSString *)macId sessionGen:(uint64_t)sessionGen {
  __weak AFBridge *weakSelf = self;
  NSString *capturedId = [macId copy];
  AFStreamDisplayCallbacks *cbs = [[AFStreamDisplayCallbacks alloc] init];
  [self _attachLegacyDisplayCallbacks:cbs forMacId:capturedId];
  cbs.onFetchSwitchDevices = ^(AFSwitchDeviceListBlock completion) {
    AFBridge *ss = weakSelf;
    if (!ss) { if (completion) completion(@[], YES); return; }
    [ss _fetchSwitchDevicesFromMacId:capturedId useZh:AFStreamUseChinese() completion:completion];
  };
  cbs.onRequestSwitchDevice = ^(NSString *targetMacId, AFSwitchDeviceResultBlock completion) {
    AFBridge *ss = weakSelf;
    BOOL liveZh = AFStreamUseChinese();
    if (!ss) { if (completion) completion(NO, liveZh ? @"桥接已释放" : @"Bridge released"); return; }
    [ss _switchDirectFromMacId:capturedId toMacId:targetMacId useZh:liveZh expectedGen:sessionGen completion:completion];
  };
  cbs.onCancelSwitchDevice = ^{
    AFBridge *ss = weakSelf;
    if (ss) { [ss cancelPendingDirectSwitch]; }
  };
  return cbs;
}

- (AFStreamDismissBlock)_makeDirectDismissForConfig:(AFStreamSessionConfig *)cfg
                                     canFallback420:(BOOL)canFallback420
                                                fps:(uint16_t)reqFps
                                         sessionGen:(uint64_t)sessionGen {
  __weak AFBridge *weakSelf = self;
  __block BOOL dismissed = NO;
  NSString *capturedId = [cfg.macId copy];
  NSDictionary<NSString *, id> *retryArgs = @{
    @"id": capturedId, @"chroma444": @NO, @"takeover": @YES, @"is_mac_host": @(cfg.isMacHost),
    @"supports_sidecar": @(cfg.supportsSidecar), @"supports_virtual_display": @(cfg.supportsVirtualDisplay),
    @"native_touch": @(cfg.nativeTouch), @"mic_enabled": @(cfg.micEnabled), @"fps": @(reqFps),
  };
  return ^(AFStreamExitReason reason, NSString * _Nullable message) {
    AFBridge *ss = weakSelf;
    if (!ss) return;
    @synchronized(ss) {
      if (dismissed) return;
      dismissed = YES;
      if (reason == AFStreamExitSwitchDevice || [ss _currentDirectStreamGen] != sessionGen) return;
      [ss _setDirectStreamActive:NO];
    }
    if (reason == AFStreamExitFallback420 && canFallback420) {
      [ss.store updateEntryForId:capturedId block:^(AFMacEntry *live) {
        live.chroma444 = NO;
        live.chroma444Src = kAFChroma444SrcFallback;
      }];
      dispatch_async(ss.workQueue, ^{ [ss _retryDirectFallback420:retryArgs attemptsLeft:3 origMsg:message]; });
      return;
    }
    if (reason == AFStreamExitUser) { [ss _noteSuccessfulSessionForReview:YES]; }
    if (ss.onDirectStreamEnded) ss.onDirectStreamEnded(capturedId, reason, message);
  };
}

- (void)_presentDirectConfig:(AFStreamSessionConfig *)cfg
                      req444:(BOOL)req444
                      reqFps:(uint16_t)reqFps
                  sessionGen:(uint64_t)gen
                     present:(AFStreamPresentProvider)present {
  __weak AFBridge *weakSelf = self;
  NSString *capturedId = [cfg.macId copy];
  void (^onStop)(void) = ^{ [weakSelf _postDirectAsync:capturedId path:@"/direct/stop" readMs:5000u]; };
  void (^onSwitch)(void) = cfg.supportsSidecar ? ^{
    [weakSelf _recordActiveSidecarMacId:capturedId];
    [weakSelf _postDirectAsync:capturedId path:@"/direct/switch_prodraw" readMs:10000u];
  } : nil;
  AFStreamDismissBlock onDismiss = [self _makeDirectDismissForConfig:cfg
                                                      canFallback420:(cfg.chroma444 || req444)
                                                                 fps:reqFps
                                                          sessionGen:gen];
  AFStreamDisplayCallbacks *dispCbs = [self _makeDisplayCallbacksForMacId:capturedId sessionGen:gen];
  present(cfg, onDismiss, onSwitch, onStop, dispCbs);
}

- (BOOL)_isSwitchValidForGen:(uint64_t)expectedGen seq:(uint64_t)switchSeq {
  @synchronized(self) {
    return self.isDirectStreamActive && [self _currentDirectStreamGen] == expectedGen &&
           [self _currentDirectSwitchSeq] == switchSeq;
  }
}

- (void)_switchDirectFromMacId:(NSString *)oldId
                       toMacId:(NSString *)targetId
                         useZh:(BOOL)useZh
                   expectedGen:(uint64_t)expectedGen
                    completion:(AFSwitchDeviceResultBlock)completion {
  uint64_t switchSeq = [self _advanceDirectSwitchSeq];
  dispatch_async(self.workQueue, ^{
    if (![self _isSwitchValidForGen:expectedGen seq:switchSeq]) {
      if (completion) completion(NO, nil); return;
    }
    if (targetId.length == 0 || [targetId isEqualToString:oldId]) {
      if (completion) completion(NO, useZh ? @"已在当前设备" : @"Already connected"); return;
    }
    AFMacEntry *target = [self.store entryForId:targetId];
    if (target == nil) {
      if (completion) completion(NO, useZh ? @"找不到目标设备" : @"Target device not found"); return;
    }
    AFStreamPresentProvider present = self.streamPresentProvider;
    if (present == nil) {
      if (completion) completion(NO, useZh ? @"当前环境不支持直连串流视图" : @"Direct stream unavailable"); return;
    }
    BOOL supSc = YES, supVd = YES, natTouch = NO;
    AFClientResponse *stResp = [self _reqDirectEntry:target method:@"GET" path:@"/status" body:nil readMs:1500u];
    id stObj = (stResp.clientError == AFClientErrNone && stResp.httpStatus == 200) ? [stResp jsonObject] : nil;
    if ([stObj isKindOfClass:[NSDictionary class]]) {
      [self _cacheWiredAddrsFromStatus:(NSDictionary *)stObj forMacId:target.macId];
      NSString *stOs = AFOptStr((NSDictionary *)stObj, @"host_os");
      if (stOs.length > 0) { target.hostOs = stOs; }
      AFParseHostCapsFromStatus((NSDictionary *)stObj, &supSc, &supVd, &natTouch);
    }
    uint16_t reqFps = [self preferredDirectFps];
    if (![self _isSwitchValidForGen:expectedGen seq:switchSeq]) {
      if (completion) completion(NO, nil); return;
    }
    NSDictionary<NSString *, id> *errReply = nil;
    NSDictionary<NSString *, id> *swArgs = @{
      @"chroma444": @(target.chroma444), @"takeover": @NO, @"use_zh": @(useZh),
      @"supports_sidecar": @(supSc), @"supports_virtual_display": @(supVd),
      @"native_touch": @(natTouch), @"mic_enabled": @(target.micEnabled),
    };
    AFStreamSessionConfig *cfg = [self _negotiateDirectForEntry:target args:swArgs
                                                      usedWired:NULL probeRttMs:NULL errOut:&errReply];
    if (cfg == nil) {
      NSDictionary *ed = [errReply[@"err"] isKindOfClass:[NSDictionary class]] ? errReply[@"err"] : @{};
      NSString *msg = AFOptStr(ed, @"message") ?: (useZh ? @"切换设备失败" : @"Failed to switch device");
      if (completion) completion(NO, msg); return;
    }
    uint64_t newGen = 0u;
    @synchronized(self) {
      if (!self.isDirectStreamActive || [self _currentDirectStreamGen] != expectedGen ||
          [self _currentDirectSwitchSeq] != switchSeq) {
        [cfg clearSecrets]; [self _postDirectAsync:targetId path:@"/direct/stop" readMs:3000u];
        if (completion) completion(NO, nil); return;
      }
      newGen = [self _advanceDirectStreamGen]; [self _setDirectStreamActive:YES];
    }
    [self _removeActiveSidecarMacId:targetId withGrace:YES];
    [self _disconnectOtherActiveSidecarMacsExcept:targetId];
    [self _postDirectAsync:oldId path:@"/direct/stop" readMs:5000u];
    [self _presentDirectConfig:cfg req444:target.chroma444 reqFps:reqFps sessionGen:newGen present:present];
    if (completion) completion(YES, nil);
  });
}

- (NSDictionary<NSString *, id> *)_cmdDirectStart:(NSDictionary<NSString *, id> *)args {
  AFMacEntry *e = [self.store entryForId:AFOptStr(args, @"id")];
  if (!e) return AFErrReply(@"not_found", AFLoc(@"找不到这台设备", @"Device not found"));
  [self _disconnectOtherActiveSidecarMacsExcept:e.macId];
  AFStreamResumeProvider resume = self.streamResumeProvider;
  if (resume != nil && !AFOptBool(args, @"takeover", NO) && resume(e.macId)) {
    [self _setDirectStreamActive:YES];
    [self _removeActiveSidecarMacId:e.macId withGrace:YES];
    return AFOkReply(@{@"ok": @YES, @"resumed": @YES});
  }
  AFStreamPresentProvider present = self.streamPresentProvider;
  if (present == nil) return AFErrReply(@"unavailable", AFLoc(@"当前环境不支持直连串流视图", @"Direct stream unavailable in this environment"));
  [self _teardownMinimizedStreamBeforeDirectStartMacId:e.macId takeover:AFOptBool(args, @"takeover", NO)];

  BOOL usedWired = NO; double probeRttMs = -1.0; NSDictionary<NSString *, id> *errOut = nil;
  AFStreamSessionConfig *cfg = [self _negotiateDirectForEntry:e args:args
                                                    usedWired:&usedWired probeRttMs:&probeRttMs errOut:&errOut];
  if (cfg == nil) return errOut;

  BOOL req444 = [args[@"chroma444"] isKindOfClass:[NSNumber class]] ? [args[@"chroma444"] boolValue] : e.chroma444;
  uint16_t reqFps = [self preferredDirectFpsForArgs:args];
  uint64_t gen = [self _advanceDirectStreamGen];
  [self _setDirectStreamActive:YES];
  [self _removeActiveSidecarMacId:e.macId withGrace:YES];
  [self _presentDirectConfig:cfg req444:req444 reqFps:reqFps sessionGen:gen present:present];

  NSMutableDictionary<NSString *, id> *reply = [NSMutableDictionary dictionaryWithDictionary:@{
    @"ok": @YES, @"session_id": cfg.sessionIdHex, @"width": @(cfg.width),
    @"height": @(cfg.height), @"fps": @(cfg.fps), @"chroma444": @(cfg.chroma444),
    @"transport": usedWired ? @"usb_wired" : @"wifi",
  }];
  if (usedWired) { reply[@"probe_rtt_ms"] = @(probeRttMs); }
  return AFOkReply([reply copy]);
}

@end
