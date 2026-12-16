/**
 ******************************************************************************
 * @file    AFBridgeDirect.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AFBridge 直连协议协商：有线优选、4:4:4/帧率协商与模式设置。
 ******************************************************************************
 */

#import "AFBridgeInternal.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define AF_WIRED_PROBE_MAX          8u
#define AF_WIRED_PROBE_BUDGET_US    50000ULL
#define AF_WIRED_SELECT_MAX_RTT_US  5000ULL
#define AF_WIRED_PACING_MAX_RTT_US  2000ULL

typedef struct af_direct_v4_net {
  uint32_t net;
  uint32_t mask;
} af_direct_v4_net_st;

typedef struct af_wired_probe_slot {
  int fd;
  uint64_t startUs;
  uint64_t rttUs;
  BOOL done;
  BOOL ok;
} af_wired_probe_slot_st;

static uint64_t AFDirectNowUs(void) {
  struct timespec ts;
  memset(&ts, 0, sizeof(ts));
  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0ULL;
  return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000ULL;
}

static NSMutableDictionary<NSString *, NSArray<NSString *> *> *AFWiredAddrsCache(void) {
  static NSMutableDictionary<NSString *, NSArray<NSString *> *> *sCache = nil;
  static dispatch_once_t onceToken;
  dispatch_once(&onceToken, ^{ sCache = [NSMutableDictionary dictionary]; });
  return sCache;
}

static BOOL AFIsLocalWiredIf(const char *name) {
  if (name == NULL || name[0] == '\0') return NO;
  if (strncmp(name, "pdp_ip", 6) == 0 || strncmp(name, "utun", 4) == 0 ||
      strncmp(name, "ipsec", 5) == 0 || strncmp(name, "awdl", 4) == 0 ||
      strncmp(name, "llw", 3) == 0 || strncmp(name, "lo", 2) == 0) {
    return NO;
  }
  if (strncmp(name, "bridge", 6) == 0 || strncmp(name, "anpi", 4) == 0 ||
      strncmp(name, "usb", 3) == 0 || strncmp(name, "eth", 3) == 0) {
    return YES;
  }
  return (strncmp(name, "en", 2) == 0 && name[2] >= '1' && name[2] <= '9');
}

static void AFCollectLocalWiredNet(NSMutableArray<NSString *> *wiredIfs,
                                   af_direct_v4_net_st *nets,
                                   size_t maxNets,
                                   size_t *outNetCnt) {
  *outNetCnt = 0;
  struct ifaddrs *ifap = NULL;
  if (getifaddrs(&ifap) != 0 || ifap == NULL) return;
  for (struct ifaddrs *ifa = ifap; ifa != NULL; ifa = ifa->ifa_next) {
    if (ifa->ifa_name == NULL || ifa->ifa_addr == NULL) continue;
    unsigned int fl = ifa->ifa_flags;
    if ((fl & (IFF_UP | IFF_RUNNING)) != (IFF_UP | IFF_RUNNING) || (fl & IFF_LOOPBACK) != 0) continue;
    if (!AFIsLocalWiredIf(ifa->ifa_name)) continue;
    if (ifa->ifa_addr->sa_family == AF_INET6) {
      NSString *ifn = [NSString stringWithUTF8String:ifa->ifa_name];
      if (ifn.length > 0 && ![wiredIfs containsObject:ifn]) [wiredIfs addObject:ifn];
    } else if (ifa->ifa_addr->sa_family == AF_INET && ifa->ifa_netmask != NULL &&
               ifa->ifa_netmask->sa_family == AF_INET && *outNetCnt < maxNets) {
      uint32_t ip = ntohl(((const struct sockaddr_in *)ifa->ifa_addr)->sin_addr.s_addr);
      uint32_t mask = ntohl(((const struct sockaddr_in *)ifa->ifa_netmask)->sin_addr.s_addr);
      if (ip != 0u && mask != 0u && (ip >> 24) != 127u) {
        nets[*outNetCnt].net = (ip & mask);
        nets[*outNetCnt].mask = mask;
        (*outNetCnt)++;
      }
    }
  }
  freeifaddrs(ifap);
}

static void AFAppendWiredAddrCandidate(NSString *rawAddr, uint16_t defaultPort,
                                       NSArray<NSString *> *wiredIfs,
                                       NSMutableArray<NSString *> *outList) {
  NSString *host = nil;
  uint16_t port = defaultPort;
  if (![AFClient parseAddr:rawAddr defaultPort:defaultPort host:&host port:&port] || host.length == 0) return;
  struct in6_addr v6;
  if ([host rangeOfString:@"%"].location == NSNotFound &&
      inet_pton(AF_INET6, host.UTF8String, &v6) == 1 && IN6_IS_ADDR_LINKLOCAL(&v6)) {
    for (NSString *ifn in wiredIfs) {
      if (outList.count >= AF_WIRED_PROBE_MAX) break;
      NSString *scoped = [AFClient formatHost:[NSString stringWithFormat:@"%@%%%@", host, ifn] port:port];
      if (![outList containsObject:scoped]) [outList addObject:scoped];
    }
    return;
  }
  if (outList.count >= AF_WIRED_PROBE_MAX) return;
  NSString *fmt = [AFClient formatHost:host port:port];
  if (![outList containsObject:fmt]) [outList addObject:fmt];
}

static BOOL AFAddrMatchesLocalWired(NSString *addr, uint16_t defaultPort,
                                    NSArray<NSString *> *wiredIfs,
                                    const af_direct_v4_net_st *nets, size_t netCnt) {
  NSString *host = nil;
  uint16_t port = defaultPort;
  if (![AFClient parseAddr:addr defaultPort:defaultPort host:&host port:&port] || host.length == 0) return NO;
  NSRange pct = [host rangeOfString:@"%"];
  NSString *base = (pct.location != NSNotFound) ? [host substringToIndex:pct.location] : host;
  NSString *zone = (pct.location != NSNotFound) ? [host substringFromIndex:pct.location + 1] : nil;
  struct in_addr v4;
  if (inet_pton(AF_INET, base.UTF8String, &v4) == 1) {
    uint32_t ip = ntohl(v4.s_addr);
    for (size_t i = 0; i < netCnt; i++) {
      if ((ip & nets[i].mask) == nets[i].net) return YES;
    }
    return NO;
  }
  struct in6_addr v6;
  if (inet_pton(AF_INET6, base.UTF8String, &v6) == 1 && IN6_IS_ADDR_LINKLOCAL(&v6)) {
    return (zone.length > 0 && [wiredIfs containsObject:zone]);
  }
  return NO;
}

static int AFStartWiredProbeSock(NSString *addr, uint16_t defaultPort, BOOL *immediateOk) {
  *immediateOk = NO;
  NSString *host = nil;
  uint16_t port = defaultPort;
  if (![AFClient parseAddr:addr defaultPort:defaultPort host:&host port:&port] || host.length == 0) return -1;
  char portBuf[16] = {0};
  snprintf(portBuf, sizeof(portBuf), "%u", (unsigned)port);
  struct addrinfo hints;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_UNSPEC; hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV;
  struct addrinfo *res = NULL;
  if (getaddrinfo(host.UTF8String, portBuf, &hints, &res) != 0 || res == NULL) return -1;
  int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
  if (fd >= 0) {
    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl < 0 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0) { close(fd); fd = -1; }
  }
  if (fd >= 0) {
    int rc = connect(fd, res->ai_addr, res->ai_addrlen);
    if (rc == 0) { *immediateOk = YES; close(fd); fd = -1; }
    else if (errno != EINPROGRESS) { close(fd); fd = -1; }
  }
  freeaddrinfo(res);
  return fd;
}

static NSString * _Nullable AFProbeWiredCandidates(NSArray<NSString *> *candidates,
                                                   uint16_t defaultPort, uint64_t *outRttUs) {
  *outRttUs = UINT64_MAX;
  NSUInteger cnt = MIN(candidates.count, (NSUInteger)AF_WIRED_PROBE_MAX);
  if (cnt == 0) return nil;
  af_wired_probe_slot_st slots[AF_WIRED_PROBE_MAX];
  memset(slots, 0, sizeof(slots));
  for (NSUInteger i = 0; i < cnt; i++) {
    BOOL immOk = NO;
    slots[i].startUs = AFDirectNowUs();
    slots[i].fd = AFStartWiredProbeSock(candidates[i], defaultPort, &immOk);
    if (immOk) { slots[i].done = YES; slots[i].ok = YES; slots[i].rttUs = AFDirectNowUs() - slots[i].startUs; }
    else if (slots[i].fd < 0) { slots[i].done = YES; }
  }
  uint64_t deadlineUs = AFDirectNowUs() + AF_WIRED_PROBE_BUDGET_US;
  while (1) {
    struct pollfd pfds[AF_WIRED_PROBE_MAX];
    NSUInteger mapIdx[AF_WIRED_PROBE_MAX];
    nfds_t nfds = 0;
    BOOL hasFastWin = NO;
    for (NSUInteger i = 0; i < cnt; i++) {
      if (slots[i].ok && slots[i].rttUs < AF_WIRED_PACING_MAX_RTT_US) hasFastWin = YES;
      if (!slots[i].done && slots[i].fd >= 0) {
        pfds[nfds].fd = slots[i].fd; pfds[nfds].events = POLLOUT; pfds[nfds].revents = 0;
        mapIdx[nfds++] = i;
      }
    }
    uint64_t nowUs = AFDirectNowUs();
    if (nfds == 0 || hasFastWin || nowUs >= deadlineUs) break;
    int waitMs = MAX(1, (int)((deadlineUs - nowUs + 999ULL) / 1000ULL));
    int pr = poll(pfds, nfds, waitMs);
    if (pr <= 0) { if (pr < 0 && errno == EINTR) continue; break; }
    uint64_t doneUs = AFDirectNowUs();
    for (nfds_t k = 0; k < nfds; k++) {
      if (pfds[k].revents == 0) continue;
      af_wired_probe_slot_st *s = &slots[mapIdx[k]];
      int soErr = 0; socklen_t soLen = (socklen_t)sizeof(soErr);
      if ((pfds[k].revents & (POLLERR | POLLHUP | POLLNVAL)) == 0 &&
          getsockopt(s->fd, SOL_SOCKET, SO_ERROR, &soErr, &soLen) == 0 && soErr == 0) {
        s->ok = YES; s->rttUs = (doneUs >= s->startUs) ? (doneUs - s->startUs) : 0ULL;
      }
      close(s->fd); s->fd = -1; s->done = YES;
    }
  }
  NSInteger bestIdx = -1;
  uint64_t bestRtt = UINT64_MAX;
  for (NSUInteger i = 0; i < cnt; i++) {
    if (slots[i].fd >= 0) { close(slots[i].fd); slots[i].fd = -1; }
    if (slots[i].ok && slots[i].rttUs < bestRtt) { bestRtt = slots[i].rttUs; bestIdx = (NSInteger)i; }
  }
  if (bestIdx >= 0 && bestRtt < AF_WIRED_SELECT_MAX_RTT_US) {
    *outRttUs = bestRtt;
    return candidates[(NSUInteger)bestIdx];
  }
  return nil;
}

@implementation AFBridge (DirectNegotiation)

- (uint16_t)preferredDirectFps {
  return ([self currentScreenMaxFps] >= 110) ? 120u : 60u;
}

- (uint16_t)preferredDirectFpsForArgs:(nullable NSDictionary<NSString *, id> *)args {
  id rawFps = (args != nil) ? args[@"fps"] : nil;
  if ([rawFps isKindOfClass:[NSNumber class]]) {
    long long v = [(NSNumber *)rawFps longLongValue];
    if (v > 0) { return (v < 15) ? 15u : ((v > 120) ? 120u : (uint16_t)v); }
  }
  return [self preferredDirectFps];
}

@end

@implementation AFBridge (Direct)

- (AFClientResponse *)_reqDirectEntry:(AFMacEntry *)e addrs:(NSArray<NSString *> *)addrs
                               method:(NSString *)method path:(NSString *)p
                                 body:(nullable NSDictionary *)b readMs:(uint32_t)readMs {
  if (e.fingerprint.length != 64) {
    AFClientResponse *fail = [[AFClientResponse alloc] init];
    fail.clientError = AFClientErrWrongMac;
    fail.errorMessage = AFLoc(@"缺少有效的证书指纹", @"Missing valid certificate fingerprint");
    return fail;
  }
  NSString *tok = [self.keychain secretForKey:[AFStore tokenKeyForId:e.macId]];
  return [self.client requestMethod:method path:p addrs:addrs token:tok
                expectedFingerprint:e.fingerprint jsonBody:b connectTimeout:3000u readTimeout:readMs];
}

- (AFClientResponse *)_reqDirectEntry:(AFMacEntry *)e method:(NSString *)method path:(NSString *)p
                                 body:(nullable NSDictionary *)b readMs:(uint32_t)readMs {
  return [self _reqDirectEntry:e addrs:[AFClient prioritizeAddrsForDirect:e.addrs]
                        method:method path:p body:b readMs:readMs];
}

- (void)_cacheWiredAddrsFromStatus:(NSDictionary<NSString *, id> *)status forMacId:(NSString *)macId {
  if (macId.length == 0 || ![status isKindOfClass:[NSDictionary class]]) return;
  NSString *os = [AFOptStr(status, @"host_os") lowercaseString];
  if ([os isEqualToString:@"macos"] || [os isEqualToString:@"windows"] || [os isEqualToString:@"linux"]) {
    AFMacEntry *cur = [self.store entryForId:macId];
    if (cur != nil && ![cur.hostOs isEqualToString:os]) {
      [self.store updateEntryForId:macId block:^(AFMacEntry *live) {
        live.hostOs = os;
      }];
    }
  }
  id raw = status[@"wired_addrs"];
  if (![raw isKindOfClass:[NSArray class]]) return;
  NSMutableArray<NSString *> *parsed = [NSMutableArray array];
  for (id item in (NSArray *)raw) {
    NSString *ip = [item isKindOfClass:[NSString class]] ? (NSString *)item
                   : ([item isKindOfClass:[NSDictionary class]] ? AFOptStr((NSDictionary *)item, @"ip") : nil);
    if (ip.length > 0 && ![parsed containsObject:ip]) [parsed addObject:ip];
  }
  NSMutableDictionary<NSString *, NSArray<NSString *> *> *cache = AFWiredAddrsCache();
  @synchronized(cache) {
    if (parsed.count > 0) cache[macId] = [parsed copy]; else [cache removeObjectForKey:macId];
  }
}

- (NSArray<NSString *> *)_resolveDirectRouteForEntry:(AFMacEntry *)e
                                                args:(NSDictionary<NSString *, id> *)args
                                      wiredWinnerOut:(NSString *_Nullable *_Nonnull)wiredWinnerOut
                                           rttUsOut:(uint64_t *)rttUsOut {
  *wiredWinnerOut = nil;
  *rttUsOut = UINT64_MAX;
  uint16_t defPort = AF_DEFAULT_PORT;
  if (e.addrs.firstObject.length > 0) {
    NSString *ignHost = nil;
    (void)[AFClient parseAddr:e.addrs.firstObject defaultPort:AF_DEFAULT_PORT host:&ignHost port:&defPort];
  }
  NSMutableArray<NSString *> *wiredIfs = [NSMutableArray array];
  af_direct_v4_net_st nets[16];
  size_t netCnt = 0;
  AFCollectLocalWiredNet(wiredIfs, nets, 16u, &netCnt);

  NSMutableArray<NSString *> *candidates = [NSMutableArray array];
  id argWired = args[@"wired_addrs"];
  if ([argWired isKindOfClass:[NSArray class]]) {
    for (id item in (NSArray *)argWired) {
      if ([item isKindOfClass:[NSString class]]) AFAppendWiredAddrCandidate((NSString *)item, defPort, wiredIfs, candidates);
    }
  }
  NSArray<NSString *> *cached = nil;
  NSMutableDictionary<NSString *, NSArray<NSString *> *> *cache = AFWiredAddrsCache();
  @synchronized(cache) { cached = cache[e.macId]; }
  for (NSString *w in cached) AFAppendWiredAddrCandidate(w, defPort, wiredIfs, candidates);
  for (NSString *addr in e.addrs) {
    if (AFAddrMatchesLocalWired(addr, defPort, wiredIfs, nets, netCnt)) {
      AFAppendWiredAddrCandidate(addr, defPort, wiredIfs, candidates);
    }
  }

  NSArray<NSString *> *fallback = [AFClient prioritizeAddrsForDirect:e.addrs];
  uint64_t rttUs = UINT64_MAX;
  NSString *winner = AFProbeWiredCandidates(candidates, defPort, &rttUs);
  if (winner.length == 0) return fallback;
  *wiredWinnerOut = winner; *rttUsOut = rttUs;
  NSMutableArray<NSString *> *ordered = [NSMutableArray arrayWithCapacity:fallback.count + 1u];
  [ordered addObject:winner];
  for (NSString *a in fallback) { if (![ordered containsObject:a]) [ordered addObject:a]; }
  return [ordered copy];
}

- (NSDictionary<NSString *, id> *)_cmdListMacs {
  NSMutableArray<NSDictionary<NSString *, id> *> *outList = [NSMutableArray array];
  for (AFMacEntry *e in [self.store allEntries]) [outList addObject:[e toJSONDictionary]];
  return AFOkReply([outList copy]);
}

- (NSDictionary<NSString *, id> *)_cmdGetGlobalMode { return AFOkReply(@{@"mode": [self.store globalMode]}); }

- (NSDictionary<NSString *, id> *)_cmdSetGlobalMode:(NSDictionary<NSString *, id> *)args {
  if (![self.store setGlobalMode:AFOptStr(args, @"mode") ?: @"daily"]) {
    return AFErrReply(@"internal", AFLoc(@"保存使用模式失败", @"Failed to save display mode"));
  }
  return AFOkReply(@{@"mode": [self.store globalMode]});
}

- (NSDictionary<NSString *, id> *)_cmdSetMacMode:(NSDictionary<NSString *, id> *)args {
  NSString *macId = AFOptStr(args, @"id");
  if (macId.length == 0 || [self.store entryForId:macId] == nil) {
    return AFErrReply(@"not_found", AFLoc(@"找不到这台设备", @"Device not found"));
  }
  NSString *mode = [AFOptStr(args, @"mode") isEqualToString:@"prodraw"] ? @"prodraw" : @"daily";
  if (![self.store updateEntryForId:macId block:^(AFMacEntry *live) { live.mode = mode; }]) {
    return AFErrReply(@"internal", AFLoc(@"保存使用模式失败", @"Failed to save display mode"));
  }
  return AFOkReply(@{@"id": macId, @"mode": mode});
}

- (NSDictionary<NSString *, id> *)_cmdSetMacChroma444:(NSDictionary<NSString *, id> *)args {
  NSString *macId = AFOptStr(args, @"id");
  if (macId.length == 0 || [self.store entryForId:macId] == nil) {
    return AFErrReply(@"not_found", AFLoc(@"找不到这台设备", @"Device not found"));
  }
  BOOL enabled = AFOptBool(args, @"chroma444", NO);
  if (![self.store updateEntryForId:macId block:^(AFMacEntry *live) { live.chroma444 = enabled; }]) {
    return AFErrReply(@"internal", AFLoc(@"保存 4:4:4 开关失败", @"Failed to save 4:4:4 setting"));
  }
  return AFOkReply(@{@"id": macId, @"chroma444": @(enabled)});
}

- (nullable AFStreamSessionConfig *)_parseDirectConfig:(AFMacEntry *)e resp:(AFClientResponse *)r
                                                    px:(NSArray<NSNumber *> *)px reqFps:(uint16_t)reqFps
                                          reqChroma444:(BOOL)reqChroma444 useZh:(BOOL)useZh
                                                errOut:(NSDictionary<NSString *, id> **)errOut {
  id rawObj = [r jsonObject];
  if (![rawObj isKindOfClass:[NSDictionary class]]) {
    *errOut = AFErrReply(@"internal", useZh ? @"直连会话响应格式异常" : @"Invalid direct stream response");
    return nil;
  }
  NSDictionary *j = (NSDictionary *)rawObj;
  NSString *sid = AFOptStr(j, @"session_id") ?: @"", *mkey = AFOptStr(j, @"master_key_b64") ?: @"";
  NSString *tlsSha = AFOptStr(j, @"tls_cert_sha256") ?: @"";
  uint16_t vPort = AFOptUInt16(j, @"video_port", 0u), iPort = AFOptUInt16(j, @"input_port", 0u);
  if (sid.length == 0 || mkey.length == 0 || vPort == 0u || iPort == 0u) {
    *errOut = AFErrReply(@"internal", useZh ? @"直连会话参数不完整" : @"Incomplete direct stream parameters");
    return nil;
  }
  uint8_t fpBytes[32] = {0}, tlsBytes[32] = {0};
  if (e.fingerprint.length != 64 || tlsSha.length != 64 ||
      ![AFClient bytesFromHex:e.fingerprint outBuf:fpBytes expectedLen:32] ||
      ![AFClient bytesFromHex:tlsSha outBuf:tlsBytes expectedLen:32] ||
      ![AFClient constantTimeEqual:fpBytes b:tlsBytes length:32]) {
    *errOut = AFErrReply(@"mitm", useZh ? @"直连证书指纹校验失败" : @"Direct stream certificate verification failed");
    return nil;
  }
  NSString *winAddr = r.winningAddr.length > 0 ? r.winningAddr : (e.addrs.firstObject ?: @"");
  NSString *host = nil; uint16_t ignoredPort = 0u;
  if (![AFClient parseAddr:winAddr defaultPort:AF_DEFAULT_PORT host:&host port:&ignoredPort] || host.length == 0) {
    *errOut = AFErrReply(@"internal", useZh ? @"无法解析直连主机地址" : @"Unable to resolve host address");
    return nil;
  }
  AFStreamSessionConfig *cfg = [[AFStreamSessionConfig alloc] init];
  cfg.macId = e.macId; cfg.macName = e.name; cfg.host = host;
  cfg.videoPort = vPort; cfg.inputPort = iPort;
  cfg.audioPort = AFOptUInt16(j, @"audio_port", 0u);
  cfg.audioDownAvailable = AFOptBool(j, @"audio_down", NO);
  NSString *audErr = AFOptStr(j, @"audio_err");
  cfg.audioErr = (audErr.length > 0u) ? audErr : nil;
  cfg.sessionIdHex = sid; cfg.masterKeyB64 = mkey;
  cfg.expectedMacFpHex = [e.fingerprint lowercaseString];
  cfg.tlsCertSha256Hex = [tlsSha lowercaseString];
  cfg.width = AFOptUInt16(j, @"width", (uint16_t)[px[0] unsignedShortValue]);
  cfg.height = AFOptUInt16(j, @"height", (uint16_t)[px[1] unsignedShortValue]);
  cfg.fps = AFOptUInt16(j, @"fps", reqFps);
  cfg.chroma444 = AFOptBool(j, @"chroma444", reqChroma444);
  cfg.noCursor = AFOptBool(j, @"no_cursor", NO);
  cfg.useChineseUI = useZh;
  NSLog(@"[AFBridgeDirect] negotiated direct stream mac=%@ %ux%u@%ufps (req=%u) 444=%d no_cursor=%d",
        e.macId, (unsigned)cfg.width, (unsigned)cfg.height, (unsigned)cfg.fps,
        (unsigned)reqFps, cfg.chroma444 ? 1 : 0, cfg.noCursor ? 1 : 0);
  return cfg;
}

- (nullable NSDictionary<NSString *, id> *)_directStartErrorReply:(AFClientResponse *)r {
  if (r.clientError == AFClientErrNone && r.httpStatus == 200) return nil;
  if (r.clientError == AFClientErrNone && r.httpStatus == 412) {
    NSDictionary *ed = [[r jsonObject] isKindOfClass:[NSDictionary class]] ? (NSDictionary *)[r jsonObject] : @{};
    NSString *msg = AFOptStr(ed, @"error") ?: (AFOptStr(ed, @"message") ?: AFLoc(@"请先在 Mac 系统设置中授予屏幕录制与辅助功能权限", @"Please grant Screen Recording and Accessibility permissions in Mac System Settings"));
    return @{@"ok": @NO, @"err": @{@"code": AFOptStr(ed, @"code") ?: @"perm_missing", @"message": msg,
                                   @"perm_sc": @(AFOptBool(ed, @"perm_sc", NO)), @"perm_ax": @(AFOptBool(ed, @"perm_ax", NO))}};
  }
  if (r.clientError == AFClientErrNone && r.httpStatus == 503) {
    NSDictionary *ed = [[r jsonObject] isKindOfClass:[NSDictionary class]] ? (NSDictionary *)[r jsonObject] : @{};
    NSString *code = AFOptStr(ed, @"code") ?: @"stream_stopping";
    NSString *msg = AFOptStr(ed, @"error") ?: (AFOptStr(ed, @"message") ?: AFLoc(@"直连正在停止，请稍后重试", @"Direct stream is stopping — please try again shortly"));
    return AFErrReply(code, msg);
  }
  return AFHttpErrReply(r, AFLoc(@"启动直连失败", @"Failed to start direct stream"));
}

- (nullable AFStreamSessionConfig *)_negotiateDirectForEntry:(AFMacEntry *)e
                                                        args:(NSDictionary<NSString *, id> *)args
                                                   usedWired:(nullable BOOL *)usedWiredOut
                                                  probeRttMs:(nullable double *)probeRttMsOut
                                                      errOut:(NSDictionary<NSString *, id> **)errOut {
  BOOL req444 = [args[@"chroma444"] isKindOfClass:[NSNumber class]] ? [args[@"chroma444"] boolValue] : e.chroma444;
  BOOL takeover = AFOptBool(args, @"takeover", NO);
  BOOL useZh = AFOptBool(args, @"use_zh", AFStreamUseChinese());
  if ([args[@"use_zh"] isKindOfClass:[NSNumber class]]) { AFStreamSetPreferredChinese(useZh); }
  BOOL supSc = AFOptBool(args, @"supports_sidecar", YES);
  id rawVd = args[@"supports_virtual_display"] ?: args[@"supportsVirtualDisplay"];
  BOOL supVd = [rawVd isKindOfClass:[NSNumber class]] ? [rawVd boolValue] : supSc;
  id rawNt = args[@"native_touch"] ?: args[@"nativeTouch"];
  BOOL natTouch = [rawNt isKindOfClass:[NSNumber class]] ? [rawNt boolValue] : NO;
  BOOL micOn = [args[@"mic_enabled"] isKindOfClass:[NSNumber class]] ? [args[@"mic_enabled"] boolValue] : e.micEnabled;
  uint16_t reqFps = [self preferredDirectFpsForArgs:args];
  NSArray<NSNumber *> *px = [self currentScreenPixels];
  if (px.count != 2) px = @[@2388, @1668];

  NSString *wiredWinner = nil; uint64_t wiredRttUs = UINT64_MAX;
  NSArray<NSString *> *orderedAddrs = [self _resolveDirectRouteForEntry:e args:args
                                                         wiredWinnerOut:&wiredWinner rttUsOut:&wiredRttUs];
  BOOL lowJitterHint = (wiredWinner.length > 0 && wiredRttUs < AF_WIRED_PACING_MAX_RTT_US);
  NSMutableDictionary *req = [NSMutableDictionary dictionaryWithDictionary:@{
    @"screen": px, @"fps": @(reqFps), @"chroma444": @(req444),
    @"takeover": @(takeover), @"no_cursor": @YES, @"audio_down": @NO,
  }];
  if (lowJitterHint) { req[@"transport"] = @"wired"; }
  AFClientResponse *r = [self _reqDirectEntry:e addrs:orderedAddrs method:@"POST"
                                         path:@"/direct/start" body:req readMs:10000u];
  NSDictionary<NSString *, id> *httpErr = [self _directStartErrorReply:r];
  if (httpErr != nil) { *errOut = httpErr; return nil; }

  AFStreamSessionConfig *cfg = [self _parseDirectConfig:e resp:r px:px reqFps:reqFps
                                           reqChroma444:req444 useZh:useZh errOut:errOut];
  if (cfg == nil) return nil;
  cfg.supportsSidecar = supSc; cfg.supportsVirtualDisplay = supVd;
  cfg.nativeTouch = natTouch; cfg.micEnabled = micOn;
  NSDictionary *rjDict = [[r jsonObject] isKindOfClass:[NSDictionary class]] ? (NSDictionary *)[r jsonObject] : nil;
  NSString *startHostOs = rjDict ? AFOptStr(rjDict, @"host_os") : nil;
  BOOL fbIsMac = [args[@"is_mac_host"] isKindOfClass:[NSNumber class]] ? [args[@"is_mac_host"] boolValue] : supSc;
  cfg.isMacHost = AFDeriveIsMacHost(startHostOs, e.hostOs, fbIsMac);
  id rawAudUp = rjDict[@"audio_up_available"];
  cfg.audioUpAvailable = [rawAudUp isKindOfClass:[NSNumber class]] ? [(NSNumber *)rawAudUp boolValue] : cfg.isMacHost;
  cfg.pairedDeviceCount = [self.store allEntries].count;

  [self _promoteIfNeeded:e winningAddr:r.winningAddr];
  uint64_t nowTs = [self _nowSec]; e.lastUsed = nowTs;
  [self.store updateEntryForId:e.macId block:^(AFMacEntry *live) {
    live.lastUsed = nowTs;
    if (startHostOs.length > 0) { live.hostOs = startHostOs; }
  }];

  BOOL usedWired = (wiredWinner.length > 0 && r.winningAddr.length > 0 && [r.winningAddr isEqualToString:wiredWinner]);
  double probeRttMs = usedWired ? ((double)wiredRttUs / 1000.0) : -1.0;
  if (usedWiredOut != NULL) *usedWiredOut = usedWired;
  if (probeRttMsOut != NULL) *probeRttMsOut = probeRttMs;
  NSLog(@"[AFBridgeDirect] route mac=%@ transport=%@ probe_rtt_ms=%.2f low_jitter=%d host=%@",
        e.macId, usedWired ? @"usb_wired" : @"wifi", probeRttMs, (usedWired && lowJitterHint) ? 1 : 0, cfg.host);
  return cfg;
}

@end
