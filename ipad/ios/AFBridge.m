/**
 ******************************************************************************
 * @file    AFBridge.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 端 WKScriptMessageHandlerWithReply 桥接核心路由、设备状态与系统设置实现。
 ******************************************************************************
 */

#include "af_ipad_core.h"

#include <time.h>

#import "AFBridgeInternal.h"
#if TARGET_OS_IPHONE
#import <UIKit/UIKit.h>
#endif

@interface AFBridge (DisplayDefaultMode)
- (NSDictionary<NSString *, id> *)_cmdSetDefaultDisplayMode:(NSDictionary<NSString *, id> *)args;
@end

static NSString *const kAFActiveSidecarDefaultsKey = @"afar.active_sidecar_mac_ids";
static const uint64_t kAFSidecarDiscGraceSec = 8ULL;

@implementation AFBridge {
  dispatch_queue_t _workQueue;
  NSArray<NSNumber *> *_screenPx;
  BOOL _directStreamActive;
  uint64_t _directStreamGen;
  uint64_t _directSwitchSeq;
  NSMutableSet<NSString *> *_activeSidecarMacIds;
  NSMutableDictionary<NSString *, NSNumber *> *_sidecarDiscGraceUntilSec;
  NSUserDefaults *_sidecarDefaults;
  BOOL _sidecarWentBackground;
  BOOL _sidecarRestoredFromPersistence;
}

- (dispatch_queue_t)workQueue { return _workQueue; }
- (BOOL)isDirectStreamActive { @synchronized(self) { return _directStreamActive; } }
- (void)_setDirectStreamActive:(BOOL)active { @synchronized(self) { _directStreamActive = active; } }
- (uint64_t)_currentDirectStreamGen { @synchronized(self) { return _directStreamGen; } }
- (uint64_t)_advanceDirectStreamGen { @synchronized(self) { return ++_directStreamGen; } }
- (uint64_t)_currentDirectSwitchSeq { @synchronized(self) { return _directSwitchSeq; } }
- (uint64_t)_advanceDirectSwitchSeq { @synchronized(self) { return ++_directSwitchSeq; } }
- (void)cancelPendingDirectSwitch { (void)[self _advanceDirectSwitchSeq]; }

- (instancetype)init {
  return [self initWithStore:[[AFStore alloc] init]
                    keychain:[[AFSystemKeychain alloc] init]
                      client:[[AFClient alloc] init]
                    discover:[[AFDiscover alloc] init]];
}

- (instancetype)initWithStore:(AFStore *)store keychain:(id<AFKeychainStore>)keychain
                       client:(id<AFClientProtocol>)client discover:(id<AFDiscoverProtocol>)discover {
  self = [super init];
  if (self) {
    _store = store;
    _keychain = keychain;
    _client = client;
    _discover = discover;
    _workQueue = dispatch_queue_create("com.afar.ipad.bridge", DISPATCH_QUEUE_CONCURRENT);
    _discoverTimeoutMs = 1500u;
    _sshProbeTimeoutMs = 1500u;
    _sshPort = 22u;
    _reviewTracker = [[AFReviewTracker alloc] init];
    _activeSidecarMacIds = [NSMutableSet set];
    _sidecarDiscGraceUntilSec = [NSMutableDictionary dictionary];
    _sidecarDefaults = [NSUserDefaults standardUserDefaults];
    [self _loadPersistedSidecarMacIdsLocked];
  }
  return self;
}

#pragma mark - Active Sidecar Lifecycle Tracking

- (NSUserDefaults *)sidecarDefaults {
  @synchronized(self) { return _sidecarDefaults; }
}

- (void)setSidecarDefaults:(NSUserDefaults *)sidecarDefaults {
  NSUserDefaults *defs = sidecarDefaults ?: [NSUserDefaults standardUserDefaults];
  @synchronized(self) {
    _sidecarDefaults = defs;
    [self _loadPersistedSidecarMacIdsLocked];
  }
}

- (void)_loadPersistedSidecarMacIdsLocked {
  [_activeSidecarMacIds removeAllObjects];
  [_sidecarDiscGraceUntilSec removeAllObjects];
  _sidecarWentBackground = NO;
  _sidecarRestoredFromPersistence = NO;
  id raw = [_sidecarDefaults objectForKey:kAFActiveSidecarDefaultsKey];
  if (![raw isKindOfClass:[NSArray class]]) return;
  for (id item in (NSArray *)raw) {
    if ([item isKindOfClass:[NSString class]] && [(NSString *)item length] > 0) {
      [_activeSidecarMacIds addObject:(NSString *)item];
    }
  }
  if (_activeSidecarMacIds.count > 0) {
    _sidecarRestoredFromPersistence = YES;
  }
}

- (void)_persistActiveSidecarMacIdsLocked {
  if (_activeSidecarMacIds.count > 0) {
    [_sidecarDefaults setObject:[_activeSidecarMacIds allObjects] forKey:kAFActiveSidecarDefaultsKey];
  } else {
    [_sidecarDefaults removeObjectForKey:kAFActiveSidecarDefaultsKey];
  }
}

- (void)_recordActiveSidecarMacId:(NSString *)macId {
  if (macId.length == 0) return;
  @synchronized(self) {
    [_sidecarDiscGraceUntilSec removeObjectForKey:macId];
    [_activeSidecarMacIds addObject:macId];
    _sidecarWentBackground = NO;
    _sidecarRestoredFromPersistence = NO;
    [self _persistActiveSidecarMacIdsLocked];
  }
}

- (void)_observeActiveSidecarMacId:(NSString *)macId {
  if (macId.length == 0) return;
  uint64_t nowSec = [self _nowSec];
  @synchronized(self) {
    NSNumber *graceUntil = _sidecarDiscGraceUntilSec[macId];
    if (graceUntil != nil) {
      if (nowSec < graceUntil.unsignedLongLongValue) return;
      [_sidecarDiscGraceUntilSec removeObjectForKey:macId];
    }
    if (![_activeSidecarMacIds containsObject:macId]) {
      [_activeSidecarMacIds addObject:macId];
      [self _persistActiveSidecarMacIdsLocked];
    }
  }
}

- (void)_removeActiveSidecarMacId:(NSString *)macId withGrace:(BOOL)withGrace {
  if (macId.length == 0) return;
  uint64_t nowSec = [self _nowSec];
  @synchronized(self) {
    BOOL removed = [_activeSidecarMacIds containsObject:macId];
    if (removed) {
      [_activeSidecarMacIds removeObject:macId];
      if (_activeSidecarMacIds.count == 0) {
        _sidecarWentBackground = NO;
        _sidecarRestoredFromPersistence = NO;
      }
      [self _persistActiveSidecarMacIdsLocked];
    }
    if (withGrace) {
      _sidecarDiscGraceUntilSec[macId] = @(nowSec + kAFSidecarDiscGraceSec);
    }
  }
}

- (void)_dispatchSidecarDisconnectsForMacIds:(NSArray<NSString *> *)macIds {
  if (macIds.count == 0) return;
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
    bgTask = [[UIApplication sharedApplication]
        beginBackgroundTaskWithName:@"afar.sidecar.disc"
                  expirationHandler:endBgOnMain];
  };
  if ([NSThread isMainThread]) beginBgOnMain();
  else dispatch_async(dispatch_get_main_queue(), beginBgOnMain);
#endif
  dispatch_group_t grp = dispatch_group_create();
  for (NSString *macId in macIds) {
    dispatch_group_async(grp, _workQueue, ^{
      AFMacEntry *cur = [self.store entryForId:macId];
      if (cur != nil) {
        (void)[self _reqEntry:cur method:@"POST" path:@"/disconnect" body:@{} readMs:3000u];
      }
    });
  }
#if TARGET_OS_IPHONE
  dispatch_group_notify(grp, dispatch_get_main_queue(), endBgOnMain);
#endif
}

- (void)_disconnectOtherActiveSidecarMacsExcept:(nullable NSString *)keepMacId {
  NSMutableArray<NSString *> *targets = [NSMutableArray array];
  uint64_t nowSec = [self _nowSec];
  @synchronized(self) {
    for (NSString *macId in _activeSidecarMacIds) {
      if (keepMacId.length > 0 && [macId isEqualToString:keepMacId]) continue;
      [targets addObject:macId];
    }
    for (NSString *macId in targets) {
      [_activeSidecarMacIds removeObject:macId];
      _sidecarDiscGraceUntilSec[macId] = @(nowSec + kAFSidecarDiscGraceSec);
    }
    if (targets.count > 0) {
      if (_activeSidecarMacIds.count == 0) {
        _sidecarWentBackground = NO;
        _sidecarRestoredFromPersistence = NO;
      }
      [self _persistActiveSidecarMacIdsLocked];
    }
  }
  [self _dispatchSidecarDisconnectsForMacIds:[targets copy]];
}

- (void)_syncActiveSidecarFromStatus:(NSDictionary<NSString *, id> *)st entry:(AFMacEntry *)e {
  NSString *effOs = AFNormalizedHostOsFromStatus(st) ?: [e.hostOs lowercaseString];
  id caps = st[@"capabilities"];
  BOOL supportsSidecar = !([effOs isEqualToString:@"windows"] || [effOs isEqualToString:@"linux"] ||
                           ([caps isKindOfClass:[NSDictionary class]] && !AFOptBool(caps, @"sidecar", YES)));
  NSString *scState = AFOptStr(st, @"state") ?: @"online";
  NSString *activeMode = AFOptStr(st, @"active_mode") ?: @"";
  BOOL showingMe = AFOptBool(st, @"showing_me", NO);
  if (supportsSidecar && [scState isEqualToString:@"showing"] && showingMe &&
      ![activeMode isEqualToString:@"direct"]) {
    [self _observeActiveSidecarMacId:e.macId];
  } else if ([activeMode isEqualToString:@"direct"] ||
             (![scState isEqualToString:@"showing"] && ![scState isEqualToString:@"connecting"])) {
    [self _removeActiveSidecarMacId:e.macId withGrace:NO];
  }
}

- (void)noteAppDidEnterBackground {
  @synchronized(self) {
    if (!_directStreamActive && _activeSidecarMacIds.count > 0) {
      _sidecarWentBackground = YES;
    }
  }
}

- (void)disconnectActiveSidecarOnForegroundReturn {
  NSArray<NSString *> *targets = nil;
  uint64_t nowSec = [self _nowSec];
  @synchronized(self) {
    if (_directStreamActive || (!_sidecarWentBackground && !_sidecarRestoredFromPersistence)) {
      return;
    }
    targets = [_activeSidecarMacIds allObjects];
    [_activeSidecarMacIds removeAllObjects];
    _sidecarWentBackground = NO;
    _sidecarRestoredFromPersistence = NO;
    for (NSString *macId in targets) {
      _sidecarDiscGraceUntilSec[macId] = @(nowSec + kAFSidecarDiscGraceSec);
    }
    [self _persistActiveSidecarMacIdsLocked];
  }
  [self _dispatchSidecarDisconnectsForMacIds:targets];
}

- (void)recordAppLaunch { [self.reviewTracker recordLaunchAtSec:[self _nowSec]]; }

- (NSString *)_reviewAppVersion {
  NSString *v = [[NSBundle mainBundle] objectForInfoDictionaryKey:@"CFBundleShortVersionString"];
  return ([v isKindOfClass:[NSString class]] && v.length > 0) ? v : @"0.6.4";
}

- (void)_dispatchReviewPromptIfEligible:(BOOL)eligible {
  void (^prompt)(void (^)(void)) = eligible ? self.reviewPromptProvider : nil;
  if (prompt == nil) return;
  __weak AFBridge *weakSelf = self;
  prompt(^{
    AFBridge *ss = weakSelf;
    if (ss) [ss.reviewTracker markPromptedAtSec:[ss _nowSec] appVersion:[ss _reviewAppVersion]];
  });
}

- (void)_noteSuccessfulSessionForReview:(BOOL)allowPrompt {
  BOOL ok = [self.reviewTracker recordSuccessfulSessionAtSec:[self _nowSec] appVersion:[self _reviewAppVersion]];
  if (allowPrompt) [self _dispatchReviewPromptIfEligible:ok];
}

- (void)_maybePromptForReview {
  [self _dispatchReviewPromptIfEligible:
      [self.reviewTracker isEligibleForPromptAtSec:[self _nowSec] appVersion:[self _reviewAppVersion]]];
}

- (nullable NSArray<NSNumber *> *)currentScreenPixels { @synchronized(self) { return [_screenPx copy]; } }

- (NSInteger)currentScreenMaxFps {
  NSInteger fps = 0;
  if (self.screenMaxFpsProvider) {
    fps = self.screenMaxFpsProvider();
  }
#if TARGET_OS_IPHONE
  else {
    __block NSInteger sceneFps = 0;
    void (^readSceneFps)(void) = ^{
      for (UIScene *sc in [UIApplication sharedApplication].connectedScenes) {
        if ([sc isKindOfClass:[UIWindowScene class]]) {
          sceneFps = ((UIWindowScene *)sc).screen.maximumFramesPerSecond;
          if (sceneFps > 0) break;
        }
      }
    };
    if ([NSThread isMainThread]) readSceneFps();
    else dispatch_sync(dispatch_get_main_queue(), readSceneFps);
    fps = sceneFps;
  }
#endif
  return (fps > 0) ? fps : 60;
}

- (uint64_t)_nowSec { return self.clockProvider ? self.clockProvider() : (uint64_t)time(NULL); }

- (NSString *)_deviceName {
  if (self.deviceNameProvider) {
    NSString *n = self.deviceNameProvider();
    if (n.length > 0) return n;
  }
#if TARGET_OS_IPHONE
  NSString *n = [UIDevice currentDevice].name;
  return n.length > 0 ? n : @"iPad";
#else
  return @"iPad";
#endif
}

- (NSArray<NSString *> *)_promoteAddr:(NSString *)primary existing:(NSArray<NSString *> *)existing {
  const char **cExist = NULL;
  size_t existCnt = 0;
  if (existing.count > 0) {
    cExist = (const char **)calloc(existing.count, sizeof(const char *));
    if (cExist != NULL) {
      for (NSUInteger i = 0; i < existing.count; i++) cExist[i] = existing[i].UTF8String;
      existCnt = (size_t)existing.count;
    }
  }
  const char *cOut[AF_IPAD_ADDR_MAX] = {0};
  size_t cnt = af_ipad_merge_addrs(primary.UTF8String, cExist, existCnt, AF_IPAD_ADDR_MAX, cOut);
  NSMutableArray<NSString *> *merged = [NSMutableArray arrayWithCapacity:cnt];
  for (size_t i = 0; i < cnt; i++) [merged addObject:[NSString stringWithUTF8String:cOut[i]]];
  free(cExist);
  return [merged copy];
}

#pragma mark - WebView Command Routing

- (void)userContentController:(WKUserContentController *)ucc
      didReceiveScriptMessage:(WKScriptMessage *)message
                 replyHandler:(void (^)(id _Nullable, NSString *_Nullable))replyHandler {
  (void)ucc;
  if (![message.body isKindOfClass:[NSDictionary class]]) {
    replyHandler(AFErrReply(@"bad_request", AFLoc(@"消息格式不对", @"Invalid message format")), nil);
    return;
  }
  NSDictionary *body = (NSDictionary *)message.body;
  NSString *cmd = AFOptStr(body, @"cmd") ?: @"";
  NSDictionary *args = [body[@"args"] isKindOfClass:[NSDictionary class]] ? body[@"args"] : @{};
  [self invokeCommand:cmd args:args completion:^(NSDictionary<NSString *, id> *reply) {
    dispatch_async(dispatch_get_main_queue(), ^{ replyHandler(reply, nil); });
  }];
}

- (void)invokeCommand:(NSString *)cmd args:(NSDictionary<NSString *, id> *)args
           completion:(void (^)(NSDictionary<NSString *, id> *reply))completion {
  if ([args[@"use_zh"] isKindOfClass:[NSNumber class]]) { AFStreamSetPreferredChinese([args[@"use_zh"] boolValue]); }
  if ([cmd isEqualToString:@"plugin:biometric|authenticate"]) {
    [self _handleBiometric:args completion:completion];
    return;
  }
  dispatch_async(_workQueue, ^{
    completion([self _dispatchSyncCommand:cmd args:args ?: @{}]);
  });
}

- (NSDictionary<NSString *, id> *)_dispatchSyncCommand:(NSString *)cmd
                                                  args:(NSDictionary<NSString *, id> *)args {
  if ([cmd isEqualToString:@"cards"]) return [self _cmdCards];
  if ([cmd isEqualToString:@"card"]) return [self _cmdCard:args];
  if ([cmd isEqualToString:@"discover"]) return [self _cmdDiscover];
  if ([cmd isEqualToString:@"pair"]) return [self _cmdPair:args];
  if ([cmd isEqualToString:@"set_password"]) return [self _cmdSetPassword:args];
  if ([cmd isEqualToString:@"connect"]) return [self _cmdConnect:args];
  if ([cmd isEqualToString:@"set_screen"]) return [self _cmdSetScreen:args];
  if ([cmd isEqualToString:@"disconnect"]) return [self _cmdSimplePost:@"/disconnect" args:args body:@{}];
  if ([cmd isEqualToString:@"front"]) return [self _cmdSimplePost:@"/front" args:args body:@{}];
  if ([cmd isEqualToString:@"restart"]) return [self _cmdRestart:args];
  if ([cmd isEqualToString:@"rename"]) return [self _cmdRename:args];
  if ([cmd isEqualToString:@"keyboards"]) return [self _cmdKeyboards:args];
  if ([cmd isEqualToString:@"keyboard"]) return [self _cmdKeyboard:args];
  if ([cmd isEqualToString:@"set_scale"]) return [self _cmdSetScale:args];
  if ([cmd isEqualToString:@"remove"]) return [self _cmdRemove:args];
  if ([cmd isEqualToString:@"unlock"]) return [self _cmdUnlock:args];
  if ([cmd isEqualToString:@"list_macs"]) return [self _cmdListMacs];
  if ([cmd isEqualToString:@"get_global_mode"]) return [self _cmdGetGlobalMode];
  if ([cmd isEqualToString:@"set_global_mode"]) return [self _cmdSetGlobalMode:args];
  if ([cmd isEqualToString:@"set_mac_mode"]) return [self _cmdSetMacMode:args];
  if ([cmd isEqualToString:@"set_mac_chroma444"]) return [self _cmdSetMacChroma444:args];
  if ([cmd isEqualToString:@"set_mac_mic"]) return [self _cmdSetMacMic:args];
  if ([cmd isEqualToString:@"reorderCards"] || [cmd isEqualToString:@"reorder_cards"]) {
    return [self _cmdReorderCards:args];
  }
  if ([cmd isEqualToString:@"direct_start"]) return [self _cmdDirectStart:args];
  if ([cmd isEqualToString:@"get_displays"]) return [self _cmdGetDisplays:args];
  if ([cmd isEqualToString:@"apply_display_layout"]) return [self _cmdApplyDisplayLayout:args];
  if ([cmd isEqualToString:@"set_default_display_mode"]) return [self _cmdSetDefaultDisplayMode:args];
  return AFErrReply(@"unknown_command", AFStreamUseChinese()
      ? [NSString stringWithFormat:@"未知命令：%@", cmd]
      : [NSString stringWithFormat:@"Unknown command: %@", cmd]);
}

#pragma mark - Request & Card Helpers

- (AFClientResponse *)_reqEntry:(AFMacEntry *)e method:(NSString *)m path:(NSString *)p
                           body:(nullable NSDictionary *)b readMs:(uint32_t)readMs {
  if (e.fingerprint.length != 64) {
    AFClientResponse *fail = [[AFClientResponse alloc] init];
    fail.clientError = AFClientErrWrongMac;
    fail.errorMessage = AFLoc(@"缺少有效的证书指纹", @"Missing valid certificate fingerprint");
    return fail;
  }
  NSString *tok = [self.keychain secretForKey:[AFStore tokenKeyForId:e.macId]];
  return [self.client requestMethod:m path:p addrs:e.addrs token:tok
                expectedFingerprint:e.fingerprint jsonBody:b connectTimeout:3000u readTimeout:readMs];
}

- (void)_promoteIfNeeded:(AFMacEntry *)entry winningAddr:(nullable NSString *)winningAddr {
  if (winningAddr.length > 0 && ![entry.addrs.firstObject isEqualToString:winningAddr]) {
    entry.addrs = [self _promoteAddr:winningAddr existing:entry.addrs];
    [self.store updateEntryForId:entry.macId block:^(AFMacEntry *live) {
      live.addrs = [self _promoteAddr:winningAddr existing:live.addrs];
    }];
  }
}

static NSString *_Nullable AFNormalizedHostOsFromStatus(NSDictionary<NSString *, id> *st) {
  NSString *raw = AFOptStr(st, @"host_os");
  if (raw.length == 0) {
    return nil;
  }
  NSString *low = [raw lowercaseString];
  if ([low isEqualToString:@"macos"] ||
      [low isEqualToString:@"windows"] ||
      [low isEqualToString:@"linux"]) {
    return low;
  }
  return nil;
}

- (void)_syncEntry:(AFMacEntry *)e fromStatus:(NSDictionary<NSString *, id> *)st {
  NSString *nm = AFOptStr(st, @"name");
  NSString *usr = AFOptStr(st, @"user");
  NSString *hostOs = AFNormalizedHostOsFromStatus(st);
  NSNumber *fvNum = [st[@"filevault"] isKindOfClass:[NSNumber class]] ? st[@"filevault"] : nil;
  NSMutableArray<NSString *> *validKeys = nil;
  if ([st[@"ssh_host_keys"] isKindOfClass:[NSArray class]]) {
    validKeys = [NSMutableArray array];
    for (id item in (NSArray *)st[@"ssh_host_keys"]) {
      if ([item isKindOfClass:[NSString class]] && [(NSString *)item length] > 0) {
        [validKeys addObject:(NSString *)item];
      }
    }
  }
  BOOL dirty = NO;
  if (nm.length > 0 && ![nm isEqualToString:e.name]) {
    e.name = nm;
    dirty = YES;
  }
  if (usr.length > 0 && ![usr isEqualToString:e.user]) {
    e.user = usr;
    dirty = YES;
  }
  if (hostOs.length > 0 && ![hostOs isEqualToString:e.hostOs]) {
    e.hostOs = hostOs;
    dirty = YES;
  }
  if (fvNum != nil && fvNum.boolValue != e.filevault) {
    e.filevault = fvNum.boolValue;
    dirty = YES;
  }
  if (validKeys.count > 0 && ![validKeys isEqualToArray:e.sshHostKeys]) {
    e.sshHostKeys = [validKeys copy];
    dirty = YES;
  }
  if (e.awaitingLoginSince != 0) {
    e.awaitingLoginSince = 0;
    dirty = YES;
  }
  if (dirty) {
    [self.store updateEntryForId:e.macId block:^(AFMacEntry *live) {
      if (nm.length > 0) {
        live.name = nm;
      }
      if (usr.length > 0) {
        live.user = usr;
      }
      if (hostOs.length > 0) {
        live.hostOs = hostOs;
      }
      if (fvNum != nil) {
        live.filevault = fvNum.boolValue;
      }
      if (validKeys.count > 0) {
        live.sshHostKeys = [validKeys copy];
      }
      live.awaitingLoginSince = 0;
    }];
  }
  [self _cacheWiredAddrsFromStatus:st forMacId:e.macId];
}

- (NSDictionary<NSString *, id> *)_evalUnreachableCard:(AFMacEntry *)e
                                         wrongMacAddrs:(NSSet<NSString *> *)wrongSet {
  BOOL sshUp = NO;
  for (NSString *addr in e.addrs) {
    if ([wrongSet containsObject:addr]) continue;
    if ([self.client probeTcpAddr:addr defaultPort:self.sshPort timeoutMs:self.sshProbeTimeoutMs]) {
      sshUp = YES; break;
    }
  }
  af_ipad_card_state_et state = AF_CARD_OFFLINE;
  char rsn[64] = {0}, det[256] = {0};
  bool clearAwait = false;
  af_ipad_eval_offline_card(sshUp, e.filevault, [e canRemoteUnlock], e.awaitingLoginSince,
                            [self _nowSec], &state, rsn, sizeof(rsn), det, sizeof(det), &clearAwait);
  if (clearAwait && e.awaitingLoginSince != 0) {
    uint64_t expectedSince = e.awaitingLoginSince;
    e.awaitingLoginSince = 0;
    [self.store updateEntryForId:e.macId block:^(AFMacEntry *live) {
      if (live.awaitingLoginSince == expectedSince) live.awaitingLoginSince = 0;
    }];
  }
  return [self _cardDictForEntry:e state:state
                          reason:[NSString stringWithUTF8String:rsn]
                          detail:[NSString stringWithUTF8String:det] status:nil];
}

- (NSDictionary<NSString *, id> *)_cardFromResponse:(AFClientResponse *)resp entry:(AFMacEntry *)e {
  if (resp.clientError == AFClientErrNone) {
    [self _promoteIfNeeded:e winningAddr:resp.winningAddr];
    if (resp.httpStatus == 200 && [[resp jsonObject] isKindOfClass:[NSDictionary class]]) {
      NSDictionary *st = (NSDictionary *)[resp jsonObject];
      [self _syncEntry:e fromStatus:st];
      [self _syncActiveSidecarFromStatus:st entry:e];
      NSString *effOs = AFNormalizedHostOsFromStatus(st) ?: [e.hostOs lowercaseString];
      if (AFOptBool(st, @"screen_locked", NO) && ![effOs isEqualToString:@"windows"]) {
        return [self _cardDictForEntry:e
                                 state:AF_CARD_UNLOCK
                                reason:@"screen_locked"
                                detail:AFLoc(@"电脑已锁屏，点一下输入密码远程解锁",
                                             @"Computer is locked — tap to unlock remotely")
                                status:st];
      }
      BOOL localPw = ([self.keychain secretForKey:[AFStore passwordKeyForId:e.macId]].length > 0);
      af_ipad_card_state_et state = AF_CARD_ONLINE;
      char rsn[64] = {0};
      char det[256] = {0};
      af_ipad_eval_online_card((AFOptStr(st, @"state") ?: @"online").UTF8String,
                               AFOptStr(st, @"showing").UTF8String, localPw,
                               &state, rsn, sizeof(rsn), det, sizeof(det));
      return [self _cardDictForEntry:e state:state
                              reason:[NSString stringWithUTF8String:rsn]
                              detail:[NSString stringWithUTF8String:det] status:st];
    }
    if (resp.httpStatus == 401) {
      return [self _cardDictForEntry:e state:AF_CARD_ATTENTION
                              reason:@"unpaired"
                              detail:AFLoc(@"配对已失效，请重新配对", @"Pairing expired — please pair again")
                              status:nil];
    }
  }
  return [self _evalUnreachableCard:e wrongMacAddrs:resp.wrongMacAddrs];
}

#pragma mark - Device Queries & System Settings

- (NSDictionary<NSString *, id> *)_cmdCards {
  NSArray<AFMacEntry *> *entries = [self.store allEntries];
  if (entries.count == 0) return AFOkReply(@[]);
  NSMutableArray<AFClientResponse *> *responses = [NSMutableArray arrayWithCapacity:entries.count];
  for (NSUInteger i = 0; i < entries.count; i++) [responses addObject:[[AFClientResponse alloc] init]];

  dispatch_group_t grp = dispatch_group_create();
  for (NSUInteger i = 0; i < entries.count; i++) {
    dispatch_group_async(grp, _workQueue, ^{
      AFClientResponse *r = [self _reqEntry:entries[i] method:@"GET" path:@"/status" body:nil readMs:3000u];
      @synchronized(responses) { responses[i] = r; }
    });
  }
  dispatch_group_wait(grp, DISPATCH_TIME_FOREVER);

  BOOL anyOffline = NO;
  for (AFClientResponse *r in responses) {
    if (r.clientError != AFClientErrNone) { anyOffline = YES; break; }
  }
  NSDictionary<NSString *, NSArray<NSString *> *> *fpMap = anyOffline ? [self _discoverFingerprintMap] : @{};

  NSMutableArray<NSDictionary *> *cards = [NSMutableArray arrayWithCapacity:entries.count];
  for (NSUInteger i = 0; i < entries.count; i++) {
    AFMacEntry *e = entries[i];
    AFClientResponse *r = responses[i];
    if (r.clientError != AFClientErrNone && e.fingerprint.length == 64) {
      NSArray<NSString *> *newAddrs = fpMap[[e.fingerprint lowercaseString]];
      if (newAddrs.count > 0) {
        NSArray<NSString *> *merged = e.addrs;
        for (NSInteger j = (NSInteger)newAddrs.count - 1; j >= 0; j--) {
          merged = [self _promoteAddr:newAddrs[(NSUInteger)j] existing:merged];
        }
        e.addrs = merged;
        [self.store updateEntryForId:e.macId block:^(AFMacEntry *live) {
          NSArray<NSString *> *m = live.addrs;
          for (NSInteger k = (NSInteger)newAddrs.count - 1; k >= 0; k--) {
            m = [self _promoteAddr:newAddrs[(NSUInteger)k] existing:m];
          }
          live.addrs = m;
        }];
        r = [self _reqEntry:e method:@"GET" path:@"/status" body:nil readMs:3000u];
      }
    }
    [cards addObject:[self _cardFromResponse:r entry:e]];
  }
  return AFOkReply([cards copy]);
}

- (NSDictionary<NSString *, id> *)_cmdCard:(NSDictionary<NSString *, id> *)args {
  AFMacEntry *e = [self.store entryForId:AFOptStr(args, @"id")];
  if (!e) return AFErrReply(@"not_found", AFLoc(@"找不到这台设备", @"Device not found"));
  AFClientResponse *r = [self _reqEntry:e method:@"GET" path:@"/status" body:nil readMs:3000u];
  return AFOkReply([self _cardFromResponse:r entry:e]);
}

- (NSDictionary<NSString *, id> *)_cmdConnect:(NSDictionary<NSString *, id> *)args {
  AFMacEntry *e = [self.store entryForId:AFOptStr(args, @"id")];
  if (!e) return AFErrReply(@"not_found", AFLoc(@"找不到这台设备", @"Device not found"));
  BOOL stoppedSameDirect = [self _teardownMinimizedStreamBeforeConnectEntry:e];
  NSString *scName = AFOptStr(args, @"sidecarName") ?: AFOptStr(args, @"sidecar_name");
  NSMutableDictionary *req = [NSMutableDictionary dictionaryWithDictionary:@{
    @"keyboard": @(AFOptBool(args, @"keyboard", NO)),
    @"auto": @(AFOptBool(args, @"auto", NO)),
  }];
  if (scName.length > 0) req[@"sidecar_name"] = scName;
  NSArray<NSNumber *> *px = [self currentScreenPixels];
  if (px.count == 2) req[@"screen"] = px;

  AFClientResponse *r = [self _postConnectEntry:e body:req retryOnStreamBusy:stoppedSameDirect];
  if (r.clientError == AFClientErrNone) [self _promoteIfNeeded:e winningAddr:r.winningAddr];
  if (r.clientError == AFClientErrNone && r.httpStatus == 200) {
    uint64_t nowTs = [self _nowSec];
    e.lastUsed = nowTs;
    [self.store updateEntryForId:e.macId block:^(AFMacEntry *live) { live.lastUsed = nowTs; }];
    if (!AFOptBool(args, @"auto", NO)) {
      [self _recordActiveSidecarMacId:e.macId];
      [self _noteSuccessfulSessionForReview:NO];
    }
    return AFOkReply(@{@"ok": @YES, @"choose": @[]});
  }
  if (r.clientError == AFClientErrNone && r.httpStatus == 409) {
    id eo = [r jsonObject];
    if ([eo isKindOfClass:[NSDictionary class]] && [AFOptStr(eo, @"code") isEqualToString:@"choose_ipad"]) {
      AFClientResponse *st = [self _reqEntry:e method:@"GET" path:@"/status" body:nil readMs:3000u];
      id so = [st jsonObject];
      NSArray *nearby = (st.clientError == AFClientErrNone && st.httpStatus == 200 &&
                         [so isKindOfClass:[NSDictionary class]] && [so[@"nearby"] isKindOfClass:[NSArray class]])
                            ? so[@"nearby"] : @[];
      if (nearby.count > 0) return AFOkReply(@{@"ok": @NO, @"choose": nearby});
    }
  }
  return AFHttpErrReply(r, AFLoc(@"连接失败", @"Connection failed"));
}

- (NSDictionary<NSString *, id> *)_cmdSetScreen:(NSDictionary<NSString *, id> *)args {
  uint32_t outLong = 0, outShort = 0;
  BOOL valid = NO;
  __block CGSize sz = CGSizeZero;
  if (self.screenBoundsProvider) {
    sz = self.screenBoundsProvider();
  }
#if TARGET_OS_IPHONE
  else {
    void (^readSceneScreen)(void) = ^{
      for (UIScene *sc in [UIApplication sharedApplication].connectedScenes) {
        if ([sc isKindOfClass:[UIWindowScene class]]) {
          sz = ((UIWindowScene *)sc).screen.nativeBounds.size;
          if (sz.width > 0 && sz.height > 0) break;
        }
      }
    };
    if ([NSThread isMainThread]) readSceneScreen();
    else dispatch_sync(dispatch_get_main_queue(), readSceneScreen);
  }
#endif
  if (sz.width > 0 && sz.height > 0) {
    valid = af_ipad_normalize_screen((uint32_t)llround(sz.width), (uint32_t)llround(sz.height),
                                     &outLong, &outShort);
  }
  if (!valid && [args[@"px"] isKindOfClass:[NSArray class]]) {
    NSArray *px = (NSArray *)args[@"px"];
    if (px.count >= 2 && [px[0] isKindOfClass:[NSNumber class]] && [px[1] isKindOfClass:[NSNumber class]]) {
      valid = af_ipad_normalize_screen([px[0] unsignedIntValue], [px[1] unsignedIntValue],
                                       &outLong, &outShort);
    }
  }
  if (valid) @synchronized(self) { _screenPx = @[@(outLong), @(outShort)]; }
  return AFOkReply(nil);
}

- (NSDictionary<NSString *, id> *)_cmdSimplePost:(NSString *)path
                                            args:(NSDictionary<NSString *, id> *)args
                                            body:(NSDictionary<NSString *, id> *)body {
  AFMacEntry *e = [self.store entryForId:AFOptStr(args, @"id")];
  if (!e) return AFErrReply(@"not_found", AFLoc(@"找不到这台设备", @"Device not found"));
  if ([path isEqualToString:@"/disconnect"]) [self _teardownMinimizedStreamForMacId:nil sendStop:YES];
  AFClientResponse *r = [self _reqEntry:e method:@"POST" path:path body:body readMs:10000u];
  if (r.clientError != AFClientErrNone || r.httpStatus != 200) return AFHttpErrReply(r, AFLoc(@"操作失败", @"Operation failed"));
  [self _promoteIfNeeded:e winningAddr:r.winningAddr];
  if ([path isEqualToString:@"/disconnect"]) {
    [self _removeActiveSidecarMacId:e.macId withGrace:YES];
    [self _maybePromptForReview];
  }
  return AFOkReply(nil);
}

- (NSDictionary<NSString *, id> *)_cmdRestart:(NSDictionary<NSString *, id> *)args {
  (void)[self _teardownMinimizedStreamForMacId:nil sendStop:YES];
  return [self _cmdSimplePost:@"/restart" args:args body:@{@"reopen": @(AFOptBool(args, @"reopen", NO))}];
}

- (NSDictionary<NSString *, id> *)_cmdRename:(NSDictionary<NSString *, id> *)args {
  NSString *macId = AFOptStr(args, @"id");
  NSString *name = [AFOptStr(args, @"name")
      stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
  if (name.length == 0) return AFErrReply(@"bad_request", AFLoc(@"名称不能为空", @"Name cannot be empty"));
  NSDictionary *res = [self _cmdSimplePost:@"/settings" args:args body:@{@"name": name}];
  if ([res[@"ok"] boolValue]) {
    [self.store updateEntryForId:macId block:^(AFMacEntry *live) { live.name = name; }];
  }
  return res;
}

- (NSDictionary<NSString *, id> *)_cmdSetScale:(NSDictionary<NSString *, id> *)args {
  NSString *key = AFOptStr(args, @"key");
  if (key.length == 0) return AFErrReply(@"bad_request", AFLoc(@"缺少显示档位", @"Missing display scale"));
  return [self _cmdSimplePost:@"/settings" args:args body:@{@"scale": key}];
}

- (NSDictionary<NSString *, id> *)_cmdRemove:(NSDictionary<NSString *, id> *)args {
  NSString *macId = AFOptStr(args, @"id");
  AFMacEntry *e = [self.store entryForId:macId];
  if (!e) return AFErrReply(@"not_found", AFLoc(@"找不到这台设备", @"Device not found"));
  (void)[self _teardownMinimizedStreamForMacId:nil sendStop:YES];
  [self _removeActiveSidecarMacId:macId withGrace:NO];
  if (e.addrs.count > 0) {
    (void)[self _reqEntry:e method:@"POST" path:@"/unpair" body:@{} readMs:2000u];
  }
  [self.keychain deleteSecretForKey:[AFStore tokenKeyForId:macId]];
  [self.keychain deleteSecretForKey:[AFStore passwordKeyForId:macId]];
  [self.store removeEntryForId:macId];
  return AFOkReply(nil);
}

@end
