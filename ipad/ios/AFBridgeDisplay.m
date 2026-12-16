/**
 ******************************************************************************
 * @file    AFBridgeDisplay.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AFBridge 显示器排列与卡片摘要透传分类实现（无 UIKit 依赖）。
 ******************************************************************************
 */

#import "AFBridgeInternal.h"

@implementation AFStreamDisplayCallbacks
@end

@implementation AFBridge (Display)

- (NSDictionary<NSString *, id> *)_cardDictForEntry:(AFMacEntry *)e state:(af_ipad_card_state_et)st
                                             reason:(NSString *)rsn detail:(NSString *)det
                                             status:(nullable NSDictionary<NSString *, id> *)s {
  BOOL localPw = ([self.keychain secretForKey:[AFStore passwordKeyForId:e.macId]].length > 0);
  NSNumber *dispCnt = (s && [s[@"display_count"] isKindOfClass:[NSNumber class]]) ? s[@"display_count"] : @0;
  NSDictionary *caps = (s && [s[@"capabilities"] isKindOfClass:[NSDictionary class]]) ? (NSDictionary *)s[@"capabilities"] : nil;
  NSString *defDispMode = (s && [AFOptStr(s, @"default_display_mode") isEqualToString:@"mirror"]) ? @"mirror" : @"extend";
  NSString *cardHostOs = (s ? AFOptStr(s, @"host_os") : nil) ?: e.hostOs;
  NSString *normCardOs = [cardHostOs lowercaseString];
  BOOL isNonMacSidecar = ([normCardOs isEqualToString:@"windows"] || [normCardOs isEqualToString:@"linux"]);
  BOOL supSc = !(isNonMacSidecar || (caps != nil && !AFOptBool(caps, @"sidecar", YES)));
  BOOL supVd = (caps != nil && [caps[@"virtual_display"] isKindOfClass:[NSNumber class]]) ? [caps[@"virtual_display"] boolValue] : supSc;
  BOOL natTouch = (caps != nil && AFOptBool(caps, @"native_touch", NO));
  BOOL canRemote = ([e canRemoteUnlock] || [normCardOs isEqualToString:@"linux"]);
  return @{
    @"id": e.macId,
    @"name": e.name,
    @"addr": e.addrs.firstObject ?: @"",
    @"state": [NSString stringWithUTF8String:af_ipad_card_state_str(st)],
    @"reason": rsn ?: @"",
    @"detail": det ?: @"",
    @"showing": (s ? AFOptStr(s, @"showing") : nil) ?: [NSNull null],
    @"showing_me": @(s ? AFOptBool(s, @"showing_me", NO) : NO),
    @"showing_other": @(s ? AFOptBool(s, @"showing_other", NO) : NO),
    @"version": (s ? AFOptStr(s, @"version") : nil) ?: [NSNull null],
    @"scale": (s ? AFOptStr(s, @"scale") : nil) ?: [NSNull null],
    @"scales": (s && [s[@"scales"] isKindOfClass:[NSArray class]]) ? s[@"scales"] : @[],
    @"scale_busy": @(s ? AFOptBool(s, @"scale_busy", NO) : NO),
    @"scale_error": (s ? AFOptStr(s, @"scale_error") : nil) ?: [NSNull null],
    @"restart_error": (s ? AFOptStr(s, @"restart_error") : nil) ?: [NSNull null],
    @"filevault": @(e.filevault),
    @"auto_login": @(s ? AFOptBool(s, @"auto_login", NO) : NO),
    @"auto_restart": @(s ? AFOptBool(s, @"auto_restart", NO) : NO),
    @"remote_login": @(s ? AFOptBool(s, @"remote_login", NO) : NO),
    @"can_remote": @(canRemote),
    @"password_saved": @(localPw),
    @"keyboard": (s && [s[@"keyboard"] isKindOfClass:[NSDictionary class]]) ? s[@"keyboard"] : [NSNull null],
    @"keyboard_auto": @(s ? AFOptBool(s, @"keyboard_auto", NO) : NO),
    @"keyboard_taking": @(s ? AFOptBool(s, @"keyboard_taking", NO) : NO),
    @"keyboard_error": (s ? AFOptStr(s, @"keyboard_error") : nil) ?: [NSNull null],
    @"keyboard_released": @(s ? AFOptBool(s, @"keyboard_released", NO) : NO),
    @"keyboard_pair": (s && [s[@"keyboard_pair"] isKindOfClass:[NSDictionary class]]) ? s[@"keyboard_pair"] : [NSNull null],
    @"chroma444": @(e.chroma444),
    @"mic_enabled": @(e.micEnabled),
    @"mode": AFEntryCardMode(e, s),
    @"host_os": cardHostOs ?: [NSNull null],
    @"capabilities": caps ?: (id)[NSNull null],
    @"default_display_mode": defDispMode,
    @"supportsVirtualDisplay": @(supVd),
    @"nativeTouch": @(natTouch),
    @"active_mode": (s ? AFOptStr(s, @"active_mode") : nil) ?: [NSNull null],
    @"active_device_id": (s ? AFOptStr(s, @"active_device_id") : nil) ?: [NSNull null],
    @"display_count": dispCnt,
    @"display_mirrored": @(s ? AFOptBool(s, @"display_mirrored", NO) : NO),
    @"display_main_role": (s ? AFOptStr(s, @"display_main_role") : nil) ?: @"",
    @"ipad_side": (s ? AFOptStr(s, @"ipad_side") : nil) ?: @"",
  };
}

- (NSDictionary<NSString *, id> *)_cmdGetDisplays:(NSDictionary<NSString *, id> *)args {
  AFMacEntry *e = [self.store entryForId:AFOptStr(args, @"id")];
  if (!e) return AFErrReply(@"not_found", AFLoc(@"找不到这台设备", @"Device not found"));
  AFClientResponse *r = [self _reqEntry:e method:@"GET" path:@"/displays" body:nil readMs:5000u];
  if (r.clientError != AFClientErrNone || r.httpStatus != 200) {
    return AFHttpErrReply(r, AFLoc(@"获取显示器列表失败", @"Failed to load displays"));
  }
  [self _promoteIfNeeded:e winningAddr:r.winningAddr];
  id obj = [r jsonObject];
  if (![obj isKindOfClass:[NSDictionary class]]) {
    return AFErrReply(@"internal", AFLoc(@"显示器列表格式异常", @"Invalid display list format"));
  }
  return AFOkReply(obj);
}

- (NSDictionary<NSString *, id> *)_cmdApplyDisplayLayout:(NSDictionary<NSString *, id> *)args {
  AFMacEntry *e = [self.store entryForId:AFOptStr(args, @"id")];
  if (!e) return AFErrReply(@"not_found", AFLoc(@"找不到这台设备", @"Device not found"));
  NSMutableDictionary<NSString *, id> *body = [NSMutableDictionary dictionary];
  if ([args[@"mirror"] isKindOfClass:[NSNumber class]]) body[@"mirror"] = args[@"mirror"];
  if ([args[@"unmirror"] isKindOfClass:[NSNumber class]]) body[@"unmirror"] = args[@"unmirror"];
  NSString *mainKey = AFOptStr(args, @"main_key");
  if (mainKey != nil) body[@"main_key"] = mainKey;
  if ([args[@"items"] isKindOfClass:[NSArray class]]) body[@"items"] = args[@"items"];

  AFClientResponse *r = [self _reqEntry:e method:@"POST" path:@"/displays/layout" body:body readMs:10000u];
  if (r.clientError != AFClientErrNone || r.httpStatus != 200) {
    return AFHttpErrReply(r, AFLoc(@"应用屏幕排列失败", @"Failed to apply display layout"));
  }
  [self _promoteIfNeeded:e winningAddr:r.winningAddr];
  id obj = [r jsonObject];
  return AFOkReply([obj isKindOfClass:[NSDictionary class]] ? obj : @{});
}

- (NSDictionary<NSString *, id> *)_cmdReorderCards:(NSDictionary<NSString *, id> *)args {
  id rawIds = args[@"ids"];
  if (![rawIds isKindOfClass:[NSArray class]]) {
    return AFErrReply(@"bad_request", AFLoc(@"缺少设备排序列表", @"Missing device order list"));
  }
  NSMutableArray<NSString *> *ids = [NSMutableArray array];
  for (id item in (NSArray *)rawIds) {
    if ([item isKindOfClass:[NSString class]] && [(NSString *)item length] > 0) {
      [ids addObject:(NSString *)item];
    }
  }
  if (![self.store reorderEntriesByIds:ids]) {
    return AFErrReply(@"internal", AFLoc(@"保存设备排序失败", @"Failed to save device order"));
  }
  NSMutableArray<NSString *> *latest = [NSMutableArray array];
  for (AFMacEntry *e in [self.store allEntries]) [latest addObject:e.macId];
  return AFOkReply(@{@"ids": [latest copy]});
}

- (NSDictionary<NSString *, id> *)_cmdSetMacMic:(NSDictionary<NSString *, id> *)args {
  NSString *macId = AFOptStr(args, @"id");
  if (macId.length == 0 || [self.store entryForId:macId] == nil) {
    return AFErrReply(@"not_found", AFLoc(@"找不到这台设备", @"Device not found"));
  }
  BOOL enabled = AFOptBool(args, @"mic_enabled", YES);
  if (![self.store updateEntryForId:macId block:^(AFMacEntry *live) { live.micEnabled = enabled; }]) {
    return AFErrReply(@"internal", AFLoc(@"保存麦克风开关失败", @"Failed to save microphone setting"));
  }
  return AFOkReply(@{@"id": macId, @"mic_enabled": @(enabled)});
}

- (AFSwitchDeviceItem *)_switchItemForEntry:(AFMacEntry *)e
                                  currentId:(NSString *)currentId
                                       resp:(nullable AFClientResponse *)r
                                      useZh:(BOOL)useZh {
  AFSwitchDeviceItem *item = [[AFSwitchDeviceItem alloc] init];
  item.macId = e.macId;
  item.name = e.name.length > 0 ? e.name : (useZh ? @"电脑" : @"Computer");
  if ([e.macId isEqualToString:currentId]) {
    item.isCurrent = YES;
    item.canSwitch = NO;
    item.statusText = useZh ? @"当前连接" : @"Connected";
    return item;
  }
  id obj = (r != nil && r.clientError == AFClientErrNone && r.httpStatus == 200) ? [r jsonObject] : nil;
  if ([obj isKindOfClass:[NSDictionary class]]) {
    NSDictionary *st = (NSDictionary *)obj;
    [self _promoteIfNeeded:e winningAddr:r.winningAddr];
    [self _cacheWiredAddrsFromStatus:st forMacId:e.macId];
    id caps = st[@"capabilities"];
    BOOL directOk = ([caps isKindOfClass:[NSDictionary class]] && AFOptBool(caps, @"direct", NO));
    item.canSwitch = directOk;
    item.statusText = directOk ? (useZh ? @"在线 · 点击切换" : @"Online · Tap to switch")
                               : (useZh ? @"旧版本不支持直连" : @"Direct mode unsupported");
    return item;
  }
  item.canSwitch = NO;
  item.statusText = useZh ? @"离线或不可达" : @"Offline";
  return item;
}

- (AFSwitchDeviceItem *)_probingSwitchItemForEntry:(AFMacEntry *)e useZh:(BOOL)useZh {
  AFSwitchDeviceItem *item = [[AFSwitchDeviceItem alloc] init];
  item.macId = e.macId;
  item.name = e.name.length > 0 ? e.name : (useZh ? @"电脑" : @"Computer");
  item.isCurrent = NO;
  item.canSwitch = NO;
  item.probing = YES;
  item.statusText = useZh ? @"检测中…" : @"Checking...";
  return item;
}

- (void)_fetchSwitchDevicesFromMacId:(NSString *)currentId
                               useZh:(BOOL)useZh
                          completion:(AFSwitchDeviceListBlock)completion {
  if (completion == nil) return;
  dispatch_async(self.workQueue, ^{
    NSArray<AFMacEntry *> *entries = [self.store allEntries];
    if (entries.count == 0u) { completion(@[], YES); return; }
    NSMutableArray<AFSwitchDeviceItem *> *items = [NSMutableArray arrayWithCapacity:entries.count];
    NSMutableArray<NSNumber *> *probeIndices = [NSMutableArray array];
    NSMutableArray<NSArray<NSString *> *> *probeAddrLists = [NSMutableArray array];
    for (NSUInteger i = 0u; i < entries.count; i++) {
      AFMacEntry *e = entries[i];
      BOOL isCur = [e.macId isEqualToString:currentId];
      NSArray<NSString *> *addrs = (!isCur && e.fingerprint.length == 64u) ? AFSwitchProbeAddrs(e.addrs, 2u) : @[];
      if (addrs.count > 0u) {
        [items addObject:[self _probingSwitchItemForEntry:e useZh:useZh]];
        [probeIndices addObject:@(i)];
        [probeAddrLists addObject:addrs];
      } else {
        [items addObject:[self _switchItemForEntry:e currentId:currentId resp:nil useZh:useZh]];
      }
    }
    __block NSUInteger remaining = probeIndices.count;
    if (remaining == 0u) {
      completion([[NSArray alloc] initWithArray:items copyItems:YES], YES);
      return;
    }
    completion([[NSArray alloc] initWithArray:items copyItems:YES], NO);
    for (NSUInteger k = 0u; k < probeIndices.count; k++) {
      NSUInteger idx = [probeIndices[k] unsignedIntegerValue];
      AFMacEntry *e = entries[idx];
      NSArray<NSString *> *addrs = probeAddrLists[k];
      dispatch_async(self.workQueue, ^{
        NSString *tok = [self.keychain secretForKey:[AFStore tokenKeyForId:e.macId]];
        AFClientResponse *r = [self.client requestMethod:@"GET" path:@"/status" addrs:addrs token:tok
                                     expectedFingerprint:e.fingerprint jsonBody:nil
                                          connectTimeout:500u readTimeout:700u];
        AFSwitchDeviceItem *updated = [self _switchItemForEntry:e currentId:currentId resp:r useZh:useZh];
        @synchronized(items) {
          items[idx] = updated;
          if (remaining > 0u) { remaining--; }
          BOOL done = (remaining == 0u);
          NSArray<AFSwitchDeviceItem *> *snap = [[NSArray alloc] initWithArray:items copyItems:YES];
          completion(snap, done);
        }
      });
    }
  });
}

- (void)_attachLegacyDisplayCallbacks:(AFStreamDisplayCallbacks *)cbs forMacId:(NSString *)macId {
  __weak AFBridge *weakSelf = self;
  NSString *capturedId = [macId copy];
  cbs.onFetchDisplays = ^(AFDisplayResultBlock completion) {
    AFBridge *ss = weakSelf;
    if (!ss) { if (completion) completion(nil, @"internal", AFLoc(@"桥接已释放", @"Bridge released")); return; }
    dispatch_async(ss.workQueue, ^{
      AFMacEntry *cur = [ss.store entryForId:capturedId];
      if (!cur) { if (completion) completion(nil, @"not_found", AFLoc(@"找不到这台设备", @"Device not found")); return; }
      AFClientResponse *resp = [ss _reqEntry:cur method:@"GET" path:@"/displays" body:nil readMs:5000u];
      if (resp.clientError != AFClientErrNone || resp.httpStatus != 200) {
        NSDictionary *er = AFHttpErrReply(resp, AFLoc(@"获取显示器列表失败", @"Failed to load displays"))[@"err"];
        if (completion) completion(nil, AFOptStr(er, @"code"), AFOptStr(er, @"message"));
        return;
      }
      [ss _promoteIfNeeded:cur winningAddr:resp.winningAddr];
      id obj = [resp jsonObject];
      if ([obj isKindOfClass:[NSDictionary class]]) {
        if (completion) completion((NSDictionary *)obj, nil, nil);
      } else if (completion) {
        completion(nil, @"internal", AFLoc(@"显示器列表格式异常", @"Invalid display list format"));
      }
    });
  };
  cbs.onApplyLayout = ^(NSDictionary<NSString *, id> *payload, AFDisplayResultBlock completion) {
    AFBridge *ss = weakSelf;
    if (!ss) { if (completion) completion(nil, @"internal", AFLoc(@"桥接已释放", @"Bridge released")); return; }
    NSDictionary<NSString *, id> *bodyCopy = [payload copy] ?: @{};
    dispatch_async(ss.workQueue, ^{
      AFMacEntry *cur = [ss.store entryForId:capturedId];
      if (!cur) { if (completion) completion(nil, @"not_found", AFLoc(@"找不到这台设备", @"Device not found")); return; }
      AFClientResponse *resp = [ss _reqEntry:cur method:@"POST" path:@"/displays/layout"
                                        body:bodyCopy readMs:10000u];
      if (resp.clientError != AFClientErrNone || resp.httpStatus != 200) {
        NSDictionary *er = AFHttpErrReply(resp, AFLoc(@"应用屏幕排列失败", @"Failed to apply display layout"))[@"err"];
        if (completion) completion(nil, AFOptStr(er, @"code"), AFOptStr(er, @"message"));
        return;
      }
      [ss _promoteIfNeeded:cur winningAddr:resp.winningAddr];
      id obj = [resp jsonObject];
      if (completion) completion([obj isKindOfClass:[NSDictionary class]] ? (NSDictionary *)obj : @{}, nil, nil);
    });
  };
  cbs.onSetMicEnabled = ^(BOOL enabled) {
    AFBridge *ss = weakSelf;
    if (!ss) return;
    [ss.store updateEntryForId:capturedId block:^(AFMacEntry *live) { live.micEnabled = enabled; }];
  };
  cbs.onSyncClipboardPng = ^(NSData *pngData, AFSwitchDeviceResultBlock completion) {
    AFBridge *ss = weakSelf;
    if (!ss) {
      if (completion) completion(NO, AFLoc(@"桥接已释放", @"Bridge released"));
      return;
    }
    [ss _syncClipboardPng:pngData forMacId:capturedId completion:completion];
  };
}

- (void)_syncClipboardPng:(NSData *)pngData
                 forMacId:(NSString *)macId
               completion:(void (^)(BOOL ok, NSString * _Nullable errMsg))completion {
  if (!AFStreamValidateClipboardPngData(pngData)) {
    if (completion) completion(NO, AFLoc(@"截图数据无效或超过 10MB 上限", @"Image is invalid or exceeds the 10MB limit"));
    return;
  }
  NSString *capturedId = [macId copy];
  NSData *payload = [pngData copy];
  dispatch_async(self.workQueue, ^{
    AFMacEntry *cur = [self.store entryForId:capturedId];
    if (!cur) {
      if (completion) completion(NO, AFLoc(@"找不到这台设备", @"Device not found"));
      return;
    }
    if (cur.fingerprint.length != 64u) {
      if (completion) completion(NO, AFLoc(@"缺少有效的证书指纹", @"Missing valid certificate fingerprint"));
      return;
    }
    NSString *tok = [self.keychain secretForKey:[AFStore tokenKeyForId:cur.macId]];
    NSArray<NSString *> *addrs = [AFClient prioritizeAddrsForDirect:cur.addrs];
    AFClientResponse *resp = [self.client requestMethod:@"POST"
                                                   path:@"/clipboard/image"
                                                  addrs:addrs
                                                  token:tok
                                    expectedFingerprint:cur.fingerprint
                                                rawBody:payload
                                            contentType:@"image/png"
                                         connectTimeout:2000u
                                            readTimeout:8000u];
    if (resp.clientError == AFClientErrNone && resp.httpStatus == 200) {
      [self _promoteIfNeeded:cur winningAddr:resp.winningAddr];
      if (completion) completion(YES, nil);
      return;
    }
    if (resp.clientError == AFClientErrNone && resp.httpStatus == 404) {
      if (completion) completion(NO, AFLoc(@"请先更新电脑端 Afar 后再粘贴截图",
                                           @"Update Afar on your computer to paste images"));
      return;
    }
    if (resp.clientError == AFClientErrNone && resp.httpStatus == 413) {
      if (completion) completion(NO, AFLoc(@"截图体积超过电脑端上限，请裁剪后重试",
                                           @"Image is too large for the host clipboard"));
      return;
    }
    NSDictionary *er = AFHttpErrReply(resp, AFLoc(@"同步截图到电脑失败", @"Failed to send image to computer"))[@"err"];
    NSString *msg = AFOptStr(er, @"message") ?: AFLoc(@"同步截图到电脑失败", @"Failed to send image to computer");
    if (completion) completion(NO, msg);
  });
}

@end

@interface AFBridge (DisplayDefaultMode)
- (NSDictionary<NSString *, id> *)_cmdSetDefaultDisplayMode:(NSDictionary<NSString *, id> *)args;
@end

@implementation AFBridge (DisplayDefaultMode)

- (NSDictionary<NSString *, id> *)_cmdSetDefaultDisplayMode:(NSDictionary<NSString *, id> *)args {
  AFMacEntry *e = [self.store entryForId:AFOptStr(args, @"id")];
  if (!e) return AFErrReply(@"not_found", AFLoc(@"找不到这台设备", @"Device not found"));
  NSString *mode = AFOptStr(args, @"mode");
  if (![mode isEqualToString:@"extend"] && ![mode isEqualToString:@"mirror"]) {
    return AFErrReply(@"bad_request", AFLoc(@"显示方式参数无效", @"Invalid display mode"));
  }
  AFClientResponse *r = [self _reqEntry:e method:@"POST" path:@"/display/default-mode"
                                   body:@{@"mode": mode} readMs:5000u];
  if (r.clientError != AFClientErrNone || r.httpStatus != 200) {
    return AFHttpErrReply(r, AFLoc(@"设置默认显示方式失败", @"Failed to update default display mode"));
  }
  [self _promoteIfNeeded:e winningAddr:r.winningAddr];
  id obj = [r jsonObject];
  NSString *saved = ([obj isKindOfClass:[NSDictionary class]] &&
                     [AFOptStr((NSDictionary *)obj, @"default_display_mode") isEqualToString:@"mirror"])
                        ? @"mirror"
                        : mode;
  return AFOkReply(@{@"ok": @YES, @"default_display_mode": saved});
}

@end
