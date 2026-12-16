/**
 ******************************************************************************
 * @file    AFDiscover.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 端基于 dns_sd 的 Bonjour（_afar._tcp）局域网发现与地址去重合并实现。
 ******************************************************************************
 */

#include "af_ipad_core.h"

#include <arpa/inet.h>
#include <dns_sd.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <time.h>

#import "AFClient.h"
#import "AFDiscover.h"

static NSString *const kAFDefaultServiceType = @"_afar._tcp";

static uint64_t AFNowMs(void)
{
  struct timespec ts;
  memset(&ts, 0, sizeof(ts));
  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
  {
    return 0ULL;
  }
  return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static NSString *AFFormatSockAddr(const struct sockaddr *sa, uint16_t port, uint32_t ifaceIdx)
{
  char buf[INET6_ADDRSTRLEN] = {0};
  if (sa == NULL)
  {
    return nil;
  }
  if (sa->sa_family == AF_INET)
  {
    const struct sockaddr_in *sin = (const struct sockaddr_in *)sa;
    if (inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf)) == NULL)
    {
      return nil;
    }
    return [AFClient formatHost:[NSString stringWithUTF8String:buf] port:port];
  }
  if (sa->sa_family == AF_INET6)
  {
    const struct sockaddr_in6 *sin6 = (const struct sockaddr_in6 *)sa;
    if (inet_ntop(AF_INET6, &sin6->sin6_addr, buf, sizeof(buf)) == NULL)
    {
      return nil;
    }
    NSString *host = [NSString stringWithUTF8String:buf];
    if (IN6_IS_ADDR_LINKLOCAL(&sin6->sin6_addr) && ifaceIdx > 0)
    {
      char ifName[IF_NAMESIZE] = {0};
      if (if_indextoname(ifaceIdx, ifName) != NULL)
      {
        host = [NSString stringWithFormat:@"%@%%%s", host, ifName];
      }
    }
    return [AFClient formatHost:host port:port];
  }
  return nil;
}

@implementation AFDiscoveredMac

- (instancetype)init
{
  self = [super init];
  if (self)
  {
    _name = @"";
    _addrs = @[];
  }
  return self;
}

- (NSString *)primaryAddr
{
  return self.addrs.firstObject ?: @"";
}

- (NSDictionary<NSString *, id> *)toJSONDictionary
{
  return @{
    @"name": self.name ?: @"",
    @"addr": [self primaryAddr],
  };
}

@end

@interface AFDiscoverItem : NSObject
@property (nonatomic, copy) NSString *name;
@property (nonatomic, copy) NSString *hostTarget;
@property (nonatomic, assign) uint16_t port;
@property (nonatomic, assign) uint32_t interfaceIndex;
@property (nonatomic, strong) NSMutableArray<NSString *> *addrs;
@property (nonatomic, assign) DNSServiceRef resolveRef;
@property (nonatomic, assign) DNSServiceRef addrRef;
@end

@implementation AFDiscoverItem
- (instancetype)init
{
  self = [super init];
  if (self)
  {
    _addrs = [NSMutableArray array];
  }
  return self;
}
@end

typedef struct af_discover_ctx
{
  __unsafe_unretained NSMutableDictionary<NSString *, AFDiscoverItem *> *items;
} af_discover_ctx_st;

static void AFAddrInfoCallback(DNSServiceRef sdRef,
                               DNSServiceFlags flags,
                               uint32_t interfaceIndex,
                               DNSServiceErrorType errorCode,
                               const char *hostname,
                               const struct sockaddr *address,
                               uint32_t ttl,
                               void *context)
{
  (void)sdRef;
  (void)flags;
  (void)hostname;
  (void)ttl;
  if (errorCode != kDNSServiceErr_NoError || address == NULL || context == NULL)
  {
    return;
  }
  AFDiscoverItem *item = (__bridge AFDiscoverItem *)context;
  NSString *formatted = AFFormatSockAddr(address, item.port, interfaceIndex);
  if (formatted.length > 0 && ![item.addrs containsObject:formatted])
  {
    [item.addrs addObject:formatted];
  }
}

static void AFResolveCallback(DNSServiceRef sdRef,
                              DNSServiceFlags flags,
                              uint32_t interfaceIndex,
                              DNSServiceErrorType errorCode,
                              const char *fullname,
                              const char *hosttarget,
                              uint16_t portNet,
                              uint16_t txtLen,
                              const unsigned char *txtRecord,
                              void *context)
{
  (void)sdRef;
  (void)flags;
  (void)fullname;
  (void)txtLen;
  (void)txtRecord;
  if (errorCode != kDNSServiceErr_NoError || hosttarget == NULL || context == NULL)
  {
    return;
  }
  AFDiscoverItem *item = (__bridge AFDiscoverItem *)context;
  item.port = ntohs(portNet);
  item.hostTarget = [NSString stringWithUTF8String:hosttarget];
  item.interfaceIndex = interfaceIndex;

  if (item.addrRef == NULL && item.hostTarget.length > 0)
  {
    DNSServiceRef addrRef = NULL;
    DNSServiceErrorType err = DNSServiceGetAddrInfo(
        &addrRef, 0, kDNSServiceInterfaceIndexAny, kDNSServiceProtocol_IPv4 | kDNSServiceProtocol_IPv6,
        hosttarget, AFAddrInfoCallback, (__bridge void *)item);
    if (err == kDNSServiceErr_NoError && addrRef != NULL)
    {
      item.addrRef = addrRef;
    }
  }
}

static void AFBrowseCallback(DNSServiceRef sdRef,
                             DNSServiceFlags flags,
                             uint32_t interfaceIndex,
                             DNSServiceErrorType errorCode,
                             const char *serviceName,
                             const char *regtype,
                             const char *replyDomain,
                             void *context)
{
  (void)sdRef;
  if (errorCode != kDNSServiceErr_NoError || !(flags & kDNSServiceFlagsAdd) ||
      serviceName == NULL || regtype == NULL || replyDomain == NULL || context == NULL)
  {
    return;
  }
  af_discover_ctx_st *ctx = (af_discover_ctx_st *)context;
  NSString *name = [NSString stringWithUTF8String:serviceName];
  if (name.length == 0 || ctx->items[name] != nil)
  {
    return;
  }
  AFDiscoverItem *item = [[AFDiscoverItem alloc] init];
  item.name = name;
  ctx->items[name] = item;

  DNSServiceRef resolveRef = NULL;
  (void)interfaceIndex;
  DNSServiceErrorType err = DNSServiceResolve(
      &resolveRef, 0, kDNSServiceInterfaceIndexAny, serviceName, regtype, replyDomain,
      AFResolveCallback, (__bridge void *)item);
  if (err == kDNSServiceErr_NoError && resolveRef != NULL)
  {
    item.resolveRef = resolveRef;
  }
}

@implementation AFDiscover

- (instancetype)init
{
  return [self initWithServiceType:kAFDefaultServiceType];
}

- (instancetype)initWithServiceType:(NSString *)serviceType
{
  self = [super init];
  if (self)
  {
    _serviceType = [serviceType copy];
  }
  return self;
}

+ (NSArray<NSString *> *)dedupAndMergeAddrs:(NSArray<NSString *> *)candidates
                                   maxCount:(NSUInteger)maxCount
{
  if (candidates.count == 0 || maxCount == 0)
  {
    return @[];
  }
  NSUInteger cap = (maxCount > AF_IPAD_ADDR_MAX) ? AF_IPAD_ADDR_MAX : maxCount;
  NSMutableArray<NSString *> *normalized = [NSMutableArray arrayWithCapacity:candidates.count];
  for (NSString *raw in candidates)
  {
    NSString *host = nil;
    uint16_t port = 0;
    if ([AFClient parseAddr:raw defaultPort:AF_DEFAULT_PORT host:&host port:&port] && host.length > 0)
    {
      [normalized addObject:[AFClient formatHost:host port:port]];
    }
  }
  if (normalized.count == 0)
  {
    return @[];
  }
  NSArray<NSString *> *prioritized = [AFClient prioritizeAddrsForDirect:normalized];
  const char **cIn = (const char **)calloc(prioritized.count, sizeof(const char *));
  const char **cOut = (const char **)calloc(cap, sizeof(const char *));
  if (!cIn || !cOut)
  {
    free(cIn);
    free(cOut);
    return @[];
  }
  for (NSUInteger i = 0; i < prioritized.count; i++)
  {
    cIn[i] = prioritized[i].UTF8String;
  }
  size_t outCnt = af_ipad_merge_addrs(NULL, cIn, (size_t)prioritized.count, (size_t)cap, cOut);
  NSMutableArray<NSString *> *result = [NSMutableArray arrayWithCapacity:outCnt];
  for (size_t i = 0; i < outCnt; i++)
  {
    [result addObject:[NSString stringWithUTF8String:cOut[i]]];
  }
  free(cIn);
  free(cOut);
  return [result copy];
}

- (void)_collectActiveRefs:(DNSServiceRef)browseRef
                     items:(NSDictionary<NSString *, AFDiscoverItem *> *)items
                      refs:(DNSServiceRef *)outRefs
                      pfds:(struct pollfd *)outPfds
                     count:(nfds_t *)outCnt
                       cap:(nfds_t)cap
{
  nfds_t n = 0;
  int bfd = DNSServiceRefSockFD(browseRef);
  if (bfd >= 0 && n < cap)
  {
    outRefs[n] = browseRef;
    outPfds[n].fd = bfd;
    outPfds[n].events = POLLIN;
    outPfds[n].revents = 0;
    n++;
  }
  for (AFDiscoverItem *item in items.allValues)
  {
    DNSServiceRef pair[2] = {item.resolveRef, item.addrRef};
    for (int i = 0; i < 2 && n < cap; i++)
    {
      if (pair[i] == NULL)
      {
        continue;
      }
      int fd = DNSServiceRefSockFD(pair[i]);
      if (fd >= 0)
      {
        outRefs[n] = pair[i];
        outPfds[n].fd = fd;
        outPfds[n].events = POLLIN;
        outPfds[n].revents = 0;
        n++;
      }
    }
  }
  *outCnt = n;
}

- (NSArray<AFDiscoveredMac *> *)_finalizeItems:(NSDictionary<NSString *, AFDiscoverItem *> *)items
{
  NSMutableArray<AFDiscoveredMac *> *results = [NSMutableArray array];
  for (AFDiscoverItem *item in items.allValues)
  {
    if (item.addrRef != NULL) { DNSServiceRefDeallocate(item.addrRef); }
    if (item.resolveRef != NULL) { DNSServiceRefDeallocate(item.resolveRef); }
    if (item.addrs.count == 0 && item.hostTarget.length > 0 && item.port > 0)
    {
      NSString *cleanHost = [item.hostTarget hasSuffix:@"."]
                                ? [item.hostTarget substringToIndex:item.hostTarget.length - 1]
                                : item.hostTarget;
      [item.addrs addObject:[AFClient formatHost:cleanHost port:item.port]];
    }
    NSArray<NSString *> *merged =
        [AFDiscover dedupAndMergeAddrs:item.addrs maxCount:AF_IPAD_ADDR_MAX];
    if (merged.count > 0)
    {
      AFDiscoveredMac *mac = [[AFDiscoveredMac alloc] init];
      mac.name = item.name;
      mac.addrs = merged;
      [results addObject:mac];
    }
  }
  [results sortUsingComparator:^NSComparisonResult(AFDiscoveredMac *a, AFDiscoveredMac *b) {
    return [a.name localizedStandardCompare:b.name];
  }];
  return [results copy];
}

- (NSArray<AFDiscoveredMac *> *)discoverWithTimeoutMs:(uint32_t)timeoutMs
{
  uint32_t waitMs = (timeoutMs > 0) ? timeoutMs : 1500u;
  NSMutableDictionary<NSString *, AFDiscoverItem *> *items = [NSMutableDictionary dictionary];
  af_discover_ctx_st ctx = {.items = items};

  DNSServiceRef browseRef = NULL;
  DNSServiceErrorType err = DNSServiceBrowse(
      &browseRef, 0, 0, self.serviceType.UTF8String, "local.", AFBrowseCallback, &ctx);
  if (err != kDNSServiceErr_NoError || browseRef == NULL)
  {
    return @[];
  }

  uint64_t deadline = AFNowMs() + waitMs;
  while (1)
  {
    uint64_t now = AFNowMs();
    if (now >= deadline) { break; }
    int rem = (int)((deadline - now > 100ULL) ? 100ULL : (deadline - now));
    DNSServiceRef activeRefs[64];
    struct pollfd pfds[64];
    nfds_t cnt = 0;
    [self _collectActiveRefs:browseRef items:items refs:activeRefs pfds:pfds count:&cnt cap:64];
    if (cnt == 0) { break; }
    int pr = poll(pfds, cnt, rem);
    if (pr <= 0) { continue; }
    BOOL broken = NO;
    for (nfds_t i = 0; i < cnt; i++)
    {
      if ((pfds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) ||
          ((pfds[i].revents & POLLIN) &&
           DNSServiceProcessResult(activeRefs[i]) != kDNSServiceErr_NoError))
      {
        broken = YES;
        break;
      }
    }
    if (broken) { break; }
  }
  NSArray<AFDiscoveredMac *> *results = [self _finalizeItems:items];
  DNSServiceRefDeallocate(browseRef);
  return results;
}

@end
