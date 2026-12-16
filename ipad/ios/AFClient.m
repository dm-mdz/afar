/**
 ******************************************************************************
 * @file    AFClient.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 端 mbedTLS 3.6.8 + 非阻塞 POSIX Socket HTTPS 客户端实现。
 *          支持 IP 字面量 SNI "afar.local"、32B SHA-256 证书固定、IPv6、多地址回退与擦零。
 ******************************************************************************
 */

#include "af_ipad_core.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <limits.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/sha256.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <psa/crypto.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#import "AFClient.h"
#import "AFStreamTypes.h"

static inline NSString *AFCliLoc(NSString *zh, NSString *en) {
  return AFStreamUseChinese() ? zh : en;
}

#define AF_HTTP_RESP_MAX (1024u * 1024u)

typedef struct af_bio_ctx {
  int fd;
  uint64_t deadlineMs;
} af_bio_ctx_st;

static uint64_t AFMonotonicMs(void) {
  struct timespec ts;
  memset(&ts, 0, sizeof(ts));
  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0ULL;
  return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static void AFEnsurePsaInit(void) {
  static dispatch_once_t onceToken;
  dispatch_once(&onceToken, ^{
    (void)psa_crypto_init();
  });
}

static int AFBioSend(void *ctx, const unsigned char *buf, size_t len) {
  af_bio_ctx_st *bio = (af_bio_ctx_st *)ctx;
  uint64_t now = AFMonotonicMs();
  if (now >= bio->deadlineMs) return MBEDTLS_ERR_SSL_TIMEOUT;
  uint64_t rem = bio->deadlineMs - now;
  int waitMs = (rem > (uint64_t)INT_MAX) ? INT_MAX : (int)rem;
  struct pollfd pfd = {.fd = bio->fd, .events = POLLOUT, .revents = 0};
  int pr = poll(&pfd, 1, waitMs);
  if (pr == 0) return MBEDTLS_ERR_SSL_TIMEOUT;
  if (pr < 0) return (errno == EINTR) ? MBEDTLS_ERR_SSL_WANT_WRITE : MBEDTLS_ERR_NET_SEND_FAILED;
  ssize_t n = send(bio->fd, buf, len, 0);
  if (n < 0) {
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return MBEDTLS_ERR_SSL_WANT_WRITE;
    return MBEDTLS_ERR_NET_SEND_FAILED;
  }
  return (int)n;
}

static int AFBioRecvTimeout(void *ctx, unsigned char *buf, size_t len, uint32_t timeoutMs) {
  af_bio_ctx_st *bio = (af_bio_ctx_st *)ctx;
  uint64_t now = AFMonotonicMs();
  if (now >= bio->deadlineMs) return MBEDTLS_ERR_SSL_TIMEOUT;
  uint64_t rem = bio->deadlineMs - now;
  int waitMs = (timeoutMs > 0 && timeoutMs < rem) ? (int)timeoutMs : (int)rem;
  struct pollfd pfd = {.fd = bio->fd, .events = POLLIN, .revents = 0};
  int pr = poll(&pfd, 1, waitMs);
  if (pr == 0) return MBEDTLS_ERR_SSL_TIMEOUT;
  if (pr < 0) return (errno == EINTR) ? MBEDTLS_ERR_SSL_WANT_READ : MBEDTLS_ERR_NET_RECV_FAILED;
  ssize_t n = recv(bio->fd, buf, len, 0);
  if (n < 0) {
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return MBEDTLS_ERR_SSL_WANT_READ;
    return MBEDTLS_ERR_NET_RECV_FAILED;
  }
  return (int)n;
}

static int AFBioRecv(void *ctx, unsigned char *buf, size_t len) {
  return AFBioRecvTimeout(ctx, buf, len, 0);
}

static int AFConnectOneAddr(const struct addrinfo *ai, uint64_t deadlineMs, BOOL *timedOut) {
  int fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
  if (fd < 0) return -1;
  int one = 1;
  (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
  int flags = fcntl(fd, F_GETFL, 0);
  if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
    close(fd);
    return -1;
  }
  int rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
  if (rc == 0) return fd;
  if (errno != EINPROGRESS) {
    close(fd);
    return -1;
  }
  struct pollfd pfd = {.fd = fd, .events = POLLOUT, .revents = 0};
  int pr = 0;
  do {
    uint64_t now = AFMonotonicMs();
    int waitMs = (deadlineMs > now) ? (int)(deadlineMs - now) : 0;
    pr = poll(&pfd, 1, waitMs);
  } while (pr < 0 && errno == EINTR);
  if (pr <= 0) {
    if (pr == 0 && timedOut != NULL) *timedOut = YES;
    close(fd);
    return -1;
  }
  int soErr = 0;
  socklen_t soLen = (socklen_t)sizeof(soErr);
  if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soErr, &soLen) != 0 || soErr != 0) {
    close(fd);
    return -1;
  }
  return fd;
}

static int AFConnectTcp(NSString *host, uint16_t port, uint32_t timeoutMs, BOOL *timedOut) {
  if (timedOut != NULL) *timedOut = NO;
  char portBuf[16] = {0};
  snprintf(portBuf, sizeof(portBuf), "%u", (unsigned)port);
  struct addrinfo hints;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  struct addrinfo *res = NULL;
  if (getaddrinfo(host.UTF8String, portBuf, &hints, &res) != 0 || res == NULL) return -1;

  uint64_t deadline = AFMonotonicMs() + ((timeoutMs > 0) ? timeoutMs : 3000u);
  int fd = -1;
  for (struct addrinfo *ai = res; ai != NULL; ai = ai->ai_next) {
    if (AFMonotonicMs() >= deadline) {
      if (timedOut != NULL) *timedOut = YES;
      break;
    }
    fd = AFConnectOneAddr(ai, deadline, timedOut);
    if (fd >= 0) break;
  }
  freeaddrinfo(res);
  return fd;
}

static NSData *AFDecodeChunkedBody(const uint8_t *raw, size_t len) {
  NSMutableData *outData = [NSMutableData data];
  size_t pos = 0;
  while (pos < len) {
    const uint8_t *crlf = memmem(raw + pos, len - pos, "\r\n", 2);
    if (crlf == NULL) return nil;
    size_t lineLen = (size_t)(crlf - (raw + pos));
    char szBuf[32] = {0};
    size_t cp = (lineLen < sizeof(szBuf) - 1) ? lineLen : (sizeof(szBuf) - 1);
    memcpy(szBuf, raw + pos, cp);
    char *semi = strchr(szBuf, ';');
    if (semi != NULL) *semi = '\0';
    char *endp = NULL;
    errno = 0;
    unsigned long chunkSize = strtoul(szBuf, &endp, 16);
    if (errno != 0 || endp == szBuf) return nil;
    while (*endp == ' ' || *endp == '\t') endp++;
    if (*endp != '\0') return nil;
    pos = (size_t)(crlf - raw) + 2;
    if (chunkSize == 0) break;
    if (chunkSize > len - pos) return nil;
    [outData appendBytes:raw + pos length:chunkSize];
    pos += chunkSize;
    if (len - pos < 2 || raw[pos] != '\r' || raw[pos + 1] != '\n') return nil;
    pos += 2;
  }
  return [outData copy];
}

static BOOL AFParseHttpResponse(const uint8_t *raw, size_t rawLen,
                                NSInteger *statusOut, NSData **bodyOut) {
  const uint8_t *sep = memmem(raw, rawLen, "\r\n\r\n", 4);
  if (sep == NULL) return NO;
  NSString *hdrStr = [[NSString alloc] initWithBytes:raw
                                              length:(size_t)(sep - raw)
                                            encoding:NSISOLatin1StringEncoding];
  NSArray<NSString *> *lines = [hdrStr componentsSeparatedByString:@"\r\n"];
  NSArray<NSString *> *parts = [lines.firstObject componentsSeparatedByString:@" "];
  NSInteger code = (parts.count >= 2) ? [parts[1] integerValue] : 0;
  if (code < 100 || code > 599) return NO;

  BOOL isChunked = NO;
  NSInteger contentLen = -1;
  for (NSUInteger i = 1; i < lines.count; i++) {
    NSRange colon = [lines[i] rangeOfString:@":"];
    if (colon.location == NSNotFound) continue;
    NSString *k = [[lines[i] substringToIndex:colon.location] lowercaseString];
    NSString *v = [[lines[i] substringFromIndex:colon.location + 1]
        stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
    if ([k isEqualToString:@"content-length"]) contentLen = [v integerValue];
    else if ([k isEqualToString:@"transfer-encoding"] &&
             [[v lowercaseString] containsString:@"chunked"]) isChunked = YES;
  }

  const uint8_t *bodyPtr = sep + 4;
  size_t bodyAvail = rawLen - (size_t)(bodyPtr - raw);
  NSData *body = nil;
  if (isChunked) {
    body = AFDecodeChunkedBody(bodyPtr, bodyAvail);
    if (body == nil) return NO;
  } else if (contentLen >= 0) {
    if ((size_t)contentLen > bodyAvail) return NO;
    body = [NSData dataWithBytes:bodyPtr length:(size_t)contentLen];
  } else {
    body = [NSData dataWithBytes:bodyPtr length:bodyAvail];
  }
  *statusOut = code;
  *bodyOut = body;
  return YES;
}

static int AFSetupAndHandshakeSsl(mbedtls_ssl_context *ssl, mbedtls_ssl_config *conf,
                                  mbedtls_entropy_context *entropy, mbedtls_ctr_drbg_context *drbg,
                                  af_bio_ctx_st *bio) {
  int rc = mbedtls_ctr_drbg_seed(drbg, mbedtls_entropy_func, entropy,
                                 (const unsigned char *)"af_ios_tls", 10);
  if (rc == 0) {
    rc = mbedtls_ssl_config_defaults(conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                     MBEDTLS_SSL_PRESET_DEFAULT);
  }
  if (rc == 0) {
    mbedtls_ssl_conf_authmode(conf, MBEDTLS_SSL_VERIFY_NONE);
    mbedtls_ssl_conf_rng(conf, mbedtls_ctr_drbg_random, drbg);
    mbedtls_ssl_conf_read_timeout(conf, 0u);
    rc = mbedtls_ssl_setup(ssl, conf);
  }
  if (rc == 0) rc = mbedtls_ssl_set_hostname(ssl, "afar.local");
  if (rc != 0) return rc;

  mbedtls_ssl_set_bio(ssl, bio, AFBioSend, AFBioRecv, AFBioRecvTimeout);
  while ((rc = mbedtls_ssl_handshake(ssl)) != 0) {
    if (rc != MBEDTLS_ERR_SSL_WANT_READ && rc != MBEDTLS_ERR_SSL_WANT_WRITE) break;
  }
  return rc;
}

typedef struct af_v4_subnet {
  uint32_t net;
  uint32_t mask;
} af_v4_subnet_st;

static BOOL AFIsWiredIfName(const char *name) {
  if (name == NULL || name[0] == '\0') return NO;
  if (strncmp(name, "bridge", 6) == 0 || strncmp(name, "anpi", 4) == 0 ||
      strncmp(name, "usb", 3) == 0 || strncmp(name, "eth", 3) == 0) {
    return YES;
  }
  if (strncmp(name, "en", 2) == 0 && name[2] >= '2' && name[2] <= '9') {
    return YES;
  }
  return NO;
}

static void AFCollectWiredLinks(NSMutableSet<NSString *> *ifNames,
                                af_v4_subnet_st *subnets,
                                size_t maxSubnets,
                                size_t *outSubnetCnt) {
  *outSubnetCnt = 0;
  struct ifaddrs *ifap = NULL;
  if (getifaddrs(&ifap) != 0 || ifap == NULL) return;
  for (struct ifaddrs *ifa = ifap; ifa != NULL; ifa = ifa->ifa_next) {
    if (ifa->ifa_name == NULL || ifa->ifa_addr == NULL) continue;
    unsigned int fl = ifa->ifa_flags;
    if ((fl & (IFF_UP | IFF_RUNNING)) != (IFF_UP | IFF_RUNNING)) continue;
    if ((fl & IFF_LOOPBACK) != 0) continue;
    if (!AFIsWiredIfName(ifa->ifa_name)) continue;
    if (ifa->ifa_addr->sa_family == AF_INET6) {
      [ifNames addObject:[NSString stringWithUTF8String:ifa->ifa_name]];
    } else if (ifa->ifa_addr->sa_family == AF_INET &&
               ifa->ifa_netmask != NULL &&
               ifa->ifa_netmask->sa_family == AF_INET &&
               *outSubnetCnt < maxSubnets) {
      const struct sockaddr_in *sin = (const struct sockaddr_in *)ifa->ifa_addr;
      const struct sockaddr_in *msk = (const struct sockaddr_in *)ifa->ifa_netmask;
      uint32_t ip = ntohl(sin->sin_addr.s_addr);
      uint32_t mask = ntohl(msk->sin_addr.s_addr);
      if (ip != 0u && mask != 0u && (ip >> 24) != 127u) {
        subnets[*outSubnetCnt].net = (ip & mask);
        subnets[*outSubnetCnt].mask = mask;
        (*outSubnetCnt)++;
      }
    }
  }
  freeifaddrs(ifap);
}

static BOOL AFIsLinkLocalAddr(NSString *addr) {
  NSString *host = nil;
  uint16_t port = 0;
  if (![AFClient parseAddr:addr defaultPort:AF_DEFAULT_PORT host:&host port:&port] || host.length == 0) {
    return NO;
  }
  NSRange pct = [host rangeOfString:@"%"];
  NSString *baseHost = (pct.location != NSNotFound) ? [host substringToIndex:pct.location] : host;
  struct in_addr v4;
  if (inet_pton(AF_INET, baseHost.UTF8String, &v4) == 1) {
    return ((ntohl(v4.s_addr) & 0xFFFF0000u) == 0xA9FE0000u);
  }
  struct in6_addr v6;
  if (inet_pton(AF_INET6, baseHost.UTF8String, &v6) == 1) {
    return IN6_IS_ADDR_LINKLOCAL(&v6) ? YES : NO;
  }
  return NO;
}

static int AFDirectAddrTier(NSString *addr,
                            NSSet<NSString *> *wiredIfs,
                            const af_v4_subnet_st *subnets,
                            size_t subnetCnt) {
  NSString *host = nil;
  uint16_t port = 0;
  if (![AFClient parseAddr:addr defaultPort:AF_DEFAULT_PORT host:&host port:&port] || host.length == 0) {
    return 2;
  }
  NSString *baseHost = host;
  NSString *zone = nil;
  NSRange pct = [host rangeOfString:@"%"];
  if (pct.location != NSNotFound) {
    baseHost = [host substringToIndex:pct.location];
    zone = [host substringFromIndex:pct.location + 1];
  }
  struct in_addr v4;
  if (inet_pton(AF_INET, baseHost.UTF8String, &v4) == 1) {
    uint32_t ip = ntohl(v4.s_addr);
    for (size_t i = 0; i < subnetCnt; i++) {
      if ((ip & subnets[i].mask) == subnets[i].net) {
        return 0;
      }
    }
    /* 未命中活跃有线网段的 169.254/16 为陈旧链路本地地址，降级到 Tier 2 避免拖慢 Wi-Fi 连接 */
    if ((ip & 0xFFFF0000u) == 0xA9FE0000u) {
      return 2;
    }
    return 1;
  }
  struct in6_addr v6;
  if (inet_pton(AF_INET6, baseHost.UTF8String, &v6) == 1) {
    if (IN6_IS_ADDR_LINKLOCAL(&v6)) {
      if (zone.length > 0 && [wiredIfs containsObject:zone]) {
        return 0;
      }
      return 2;
    }
    return 1;
  }
  return 1;
}

@implementation AFClientResponse

- (instancetype)init {
  self = [super init];
  if (self) _wrongMacAddrs = [NSSet set];
  return self;
}

- (nullable id)jsonObject {
  if (self.bodyData.length == 0) return nil;
  return [NSJSONSerialization JSONObjectWithData:self.bodyData options:0 error:NULL];
}

@end

@implementation AFClient

+ (BOOL)parseAddr:(NSString *)addr defaultPort:(uint16_t)defaultPort
             host:(NSString **)hostOut port:(uint16_t *)portOut {
  NSString *t = [addr stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
  if (t.length == 0) return NO;
  if ([t hasPrefix:@"["]) {
    NSRange close = [t rangeOfString:@"]"];
    if (close.location == NSNotFound || close.location <= 1) return NO;
    NSString *h = [t substringWithRange:NSMakeRange(1, close.location - 1)];
    uint16_t p = defaultPort;
    if (close.location + 1 < t.length) {
      if ([t characterAtIndex:close.location + 1] != ':') return NO;
      NSInteger pv = [[t substringFromIndex:close.location + 2] integerValue];
      if (pv <= 0 || pv > 65535) return NO;
      p = (uint16_t)pv;
    }
    *hostOut = h;
    *portOut = p;
    return YES;
  }
  NSArray<NSString *> *parts = [t componentsSeparatedByString:@":"];
  if (parts.count == 2) {
    NSInteger pv = [parts[1] integerValue];
    if (parts[0].length == 0 || pv <= 0 || pv > 65535) return NO;
    *hostOut = parts[0];
    *portOut = (uint16_t)pv;
    return YES;
  }
  *hostOut = t;
  *portOut = defaultPort;
  return YES;
}

+ (NSString *)formatHost:(NSString *)host port:(uint16_t)port {
  if ([host containsString:@":"] && ![host hasPrefix:@"["]) {
    return [NSString stringWithFormat:@"[%@]:%u", host, (unsigned)port];
  }
  return [NSString stringWithFormat:@"%@:%u", host, (unsigned)port];
}

+ (NSString *)hexFromBytes:(const uint8_t *)bytes length:(size_t)len {
  NSMutableString *s = [NSMutableString stringWithCapacity:len * 2];
  for (size_t i = 0; i < len; i++) [s appendFormat:@"%02x", bytes[i]];
  return [s copy];
}

+ (BOOL)bytesFromHex:(NSString *)hex outBuf:(uint8_t *)outBuf expectedLen:(size_t)expectedLen {
  if (hex.length != expectedLen * 2) return NO;
  const char *c = hex.UTF8String;
  for (size_t i = 0; i < expectedLen; i++) {
    if (!isxdigit((unsigned char)c[i * 2]) || !isxdigit((unsigned char)c[i * 2 + 1])) return NO;
    char pair[3] = {c[i * 2], c[i * 2 + 1], '\0'};
    char *end = NULL;
    unsigned long v = strtoul(pair, &end, 16);
    if (end != pair + 2) return NO;
    outBuf[i] = (uint8_t)v;
  }
  return YES;
}

+ (BOOL)constantTimeEqual:(const uint8_t *)a b:(const uint8_t *)b length:(size_t)len {
  uint8_t diff = 0;
  for (size_t i = 0; i < len; i++) diff |= (uint8_t)(a[i] ^ b[i]);
  return (diff == 0);
}

+ (NSArray<NSString *> *)_prioritizeAddrs:(NSArray<NSString *> *)addrs
                                 wiredIfs:(NSSet<NSString *> *)wiredIfs
                                  subnets:(const af_v4_subnet_st *)subnets
                                subnetCnt:(size_t)subnetCnt {
  if (addrs.count <= 1) return addrs ? [addrs copy] : @[];
  NSMutableArray<NSString *> *tier0 = [NSMutableArray array];
  NSMutableArray<NSString *> *tier1 = [NSMutableArray array];
  NSMutableArray<NSString *> *tier2 = [NSMutableArray array];
  for (NSString *addr in addrs) {
    int tier = AFDirectAddrTier(addr, wiredIfs, subnets, subnetCnt);
    if (tier == 0) [tier0 addObject:addr];
    else if (tier == 1) [tier1 addObject:addr];
    else [tier2 addObject:addr];
  }
  NSMutableArray<NSString *> *outArr = [NSMutableArray arrayWithCapacity:addrs.count];
  [outArr addObjectsFromArray:tier0];
  [outArr addObjectsFromArray:tier1];
  [outArr addObjectsFromArray:tier2];
  return [outArr copy];
}

+ (NSArray<NSString *> *)prioritizeAddrsForDirect:(NSArray<NSString *> *)addrs {
  if (addrs.count <= 1) return addrs ? [addrs copy] : @[];
  NSMutableSet<NSString *> *wiredIfs = [NSMutableSet set];
  af_v4_subnet_st subnets[16];
  size_t subnetCnt = 0;
  AFCollectWiredLinks(wiredIfs, subnets, 16u, &subnetCnt);
  return [self _prioritizeAddrs:addrs wiredIfs:wiredIfs subnets:subnets subnetCnt:subnetCnt];
}

+ (NSArray<NSString *> *)prioritizeAddrsForDirect:(NSArray<NSString *> *)addrs
                              activeWiredSubnets:(NSArray<NSArray<NSNumber *> *> *)subnets
                                  activeWiredIfs:(NSSet<NSString *> *)wiredIfs {
  if (addrs.count <= 1) return addrs ? [addrs copy] : @[];
  af_v4_subnet_st cSubnets[16];
  size_t cnt = 0;
  for (NSArray<NSNumber *> *pair in subnets) {
    if (cnt >= 16u) break;
    if ([pair isKindOfClass:[NSArray class]] && pair.count >= 2 &&
        [pair[0] isKindOfClass:[NSNumber class]] && [pair[1] isKindOfClass:[NSNumber class]]) {
      uint32_t mask = [pair[1] unsignedIntValue];
      if (mask != 0u) {
        cSubnets[cnt].net = ([pair[0] unsignedIntValue] & mask);
        cSubnets[cnt].mask = mask;
        cnt++;
      }
    }
  }
  return [self _prioritizeAddrs:addrs wiredIfs:(wiredIfs ?: [NSSet set]) subnets:cSubnets subnetCnt:cnt];
}

- (NSMutableData *)_buildHttpHeaderMethod:(NSString *)method path:(NSString *)path
                                    token:(nullable NSString *)token
                                  bodyLen:(NSUInteger)bodyLen
                                  hasBody:(BOOL)hasBody
                              contentType:(nullable NSString *)contentType {
  NSMutableString *hdr = [NSMutableString stringWithFormat:
      @"%@ %@ HTTP/1.1\r\nHost: afar.local\r\nConnection: close\r\n", method, path];
  if (token.length > 0) [hdr appendFormat:@"Authorization: Bearer %@\r\n", token];
  if (hasBody) {
    NSString *ct = (contentType.length > 0) ? contentType : @"application/octet-stream";
    [hdr appendFormat:@"Content-Type: %@\r\nContent-Length: %lu\r\n", ct, (unsigned long)bodyLen];
  }
  [hdr appendString:@"\r\n"];
  return [NSMutableData dataWithData:[hdr dataUsingEncoding:NSUTF8StringEncoding]];
}

- (AFClientErrorCode)_writeAllSsl:(mbedtls_ssl_context *)ssl data:(const uint8_t *)buf length:(size_t)len {
  size_t off = 0;
  while (off < len) {
    size_t chunk = (len - off > 16384u) ? 16384u : (len - off);
    int rc = mbedtls_ssl_write(ssl, buf + off, chunk);
    if (rc > 0) { off += (size_t)rc; continue; }
    if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
    return (rc == MBEDTLS_ERR_SSL_TIMEOUT) ? AFClientErrTimeout : AFClientErrTls;
  }
  return AFClientErrNone;
}

- (AFClientErrorCode)_readAllSsl:(mbedtls_ssl_context *)ssl outRaw:(NSMutableData *)raw {
  uint8_t chunk[4096];
  while (1) {
    int rc = mbedtls_ssl_read(ssl, chunk, sizeof(chunk));
    if (rc > 0) {
      if (raw.length + (NSUInteger)rc > AF_HTTP_RESP_MAX) {
        mbedtls_platform_zeroize(chunk, sizeof(chunk));
        return AFClientErrHttpParse;
      }
      [raw appendBytes:chunk length:(NSUInteger)rc];
      continue;
    }
    if (rc == 0 || rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) {
      mbedtls_platform_zeroize(chunk, sizeof(chunk));
      return AFClientErrNone;
    }
    if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
    mbedtls_platform_zeroize(chunk, sizeof(chunk));
    return (rc == MBEDTLS_ERR_SSL_TIMEOUT) ? AFClientErrTimeout : AFClientErrTls;
  }
}

- (BOOL)_verifyPeerPinOnSsl:(mbedtls_ssl_context *)ssl
        expectedFingerprint:(nullable NSString *)expectedFpHex
                      token:(nullable NSString *)token
                   response:(AFClientResponse *)resp {
  const mbedtls_x509_crt *peer = mbedtls_ssl_get_peer_cert(ssl);
  if (peer == NULL || peer->raw.p == NULL || peer->raw.len == 0) {
    resp.clientError = AFClientErrTls;
    resp.errorMessage = AFCliLoc(@"未收到服务端证书", @"No server certificate received");
    return NO;
  }
  uint8_t seenFp[32] = {0};
  if (mbedtls_sha256(peer->raw.p, peer->raw.len, seenFp, 0) != 0) {
    resp.clientError = AFClientErrTls;
    resp.errorMessage = AFCliLoc(@"证书指纹计算失败", @"Failed to compute certificate fingerprint");
    return NO;
  }
  resp.seenFingerprintBytes = [NSData dataWithBytes:seenFp length:sizeof(seenFp)];
  resp.seenFingerprintHex = [AFClient hexFromBytes:seenFp length:sizeof(seenFp)];

  /* Fail-closed：凡提供 expectedFingerprint（含空串）或携带 Bearer 令牌，均强制校验 64-hex 指纹 */
  if (expectedFpHex != nil || token.length > 0) {
    uint8_t expFp[32] = {0};
    if (expectedFpHex.length != 64 ||
        ![AFClient bytesFromHex:expectedFpHex outBuf:expFp expectedLen:32] ||
        ![AFClient constantTimeEqual:seenFp b:expFp length:32]) {
      resp.clientError = AFClientErrWrongMac;
      resp.errorMessage = AFCliLoc(@"证书指纹不匹配", @"Certificate fingerprint mismatch");
      return NO;
    }
  }
  return YES;
}

- (void)_exchangeHttpOnSsl:(mbedtls_ssl_context *)ssl bio:(af_bio_ctx_st *)bio
                      addr:(NSString *)addr method:(NSString *)method path:(NSString *)path
                     token:(nullable NSString *)token
       expectedFingerprint:(nullable NSString *)expectedFpHex
                   rawBody:(nullable NSData *)rawBody
               contentType:(nullable NSString *)contentType
               readTimeout:(uint32_t)readMs response:(AFClientResponse *)resp {
  if (![self _verifyPeerPinOnSsl:ssl expectedFingerprint:expectedFpHex token:token response:resp]) {
    return;
  }

  uint64_t baseMs = (readMs > 0) ? (uint64_t)readMs : 10000ULL;
  uint64_t writeMs = (rawBody.length > (256u * 1024u) && baseMs < 15000ULL) ? 15000ULL : baseMs;
  bio->deadlineMs = AFMonotonicMs() + writeMs;
  NSMutableData *hdr = [self _buildHttpHeaderMethod:method path:path token:token
                                            bodyLen:rawBody.length hasBody:(rawBody != nil)
                                        contentType:contentType];
  AFClientErrorCode writeErr = [self _writeAllSsl:ssl data:(const uint8_t *)hdr.bytes length:hdr.length];
  if (hdr.length > 0) mbedtls_platform_zeroize(hdr.mutableBytes, hdr.length);
  if (writeErr == AFClientErrNone && rawBody.length > 0) {
    writeErr = [self _writeAllSsl:ssl data:(const uint8_t *)rawBody.bytes length:rawBody.length];
  }
  if (writeErr != AFClientErrNone) {
    if (writeErr != AFClientErrTimeout) {
      /* Peer may send an early HTTP response (e.g. 413) and close before the body completes. */
      bio->deadlineMs = AFMonotonicMs() + 500ULL;
      NSMutableData *earlyRaw = [NSMutableData data];
      (void)[self _readAllSsl:ssl outRaw:earlyRaw];
      NSInteger earlyStatus = 0;
      NSData *earlyBody = nil;
      BOOL parsedEarly = (earlyRaw.length > 0 &&
          AFParseHttpResponse((const uint8_t *)earlyRaw.bytes, earlyRaw.length, &earlyStatus, &earlyBody));
      if (earlyRaw.length > 0) mbedtls_platform_zeroize(earlyRaw.mutableBytes, earlyRaw.length);
      if (parsedEarly) {
        resp.clientError = AFClientErrNone;
        resp.httpStatus = earlyStatus;
        resp.bodyData = earlyBody;
        resp.winningAddr = addr;
        return;
      }
    }
    resp.clientError = writeErr;
    resp.errorMessage = (writeErr == AFClientErrTimeout)
        ? AFCliLoc(@"请求超时", @"Request timed out")
        : AFCliLoc(@"发送请求失败", @"Failed to send request");
    return;
  }

  bio->deadlineMs = AFMonotonicMs() + baseMs;
  NSMutableData *raw = [NSMutableData data];
  AFClientErrorCode readErr = [self _readAllSsl:ssl outRaw:raw];
  NSInteger httpStatus = 0;
  NSData *parsedBody = nil;
  if (readErr != AFClientErrNone) {
    resp.clientError = readErr;
    resp.errorMessage = (readErr == AFClientErrTimeout)
        ? AFCliLoc(@"请求超时", @"Request timed out")
        : AFCliLoc(@"读取响应失败", @"Failed to read response");
  } else if (!AFParseHttpResponse((const uint8_t *)raw.bytes, raw.length, &httpStatus, &parsedBody)) {
    resp.clientError = AFClientErrHttpParse;
    resp.errorMessage = AFCliLoc(@"响应格式异常", @"Invalid response format");
  } else {
    resp.clientError = AFClientErrNone;
    resp.httpStatus = httpStatus;
    resp.bodyData = parsedBody;
    resp.winningAddr = addr;
  }
  if (raw.length > 0) mbedtls_platform_zeroize(raw.mutableBytes, raw.length);
}

- (AFClientResponse *)_performSingleAddr:(NSString *)addr method:(NSString *)method
                                    path:(NSString *)path token:(nullable NSString *)token
                     expectedFingerprint:(nullable NSString *)expectedFpHex
                                 rawBody:(nullable NSData *)rawBody
                             contentType:(nullable NSString *)contentType
                          connectTimeout:(uint32_t)connectMs readTimeout:(uint32_t)readMs {
  AFClientResponse *resp = [[AFClientResponse alloc] init];
  NSString *host = nil;
  uint16_t port = 0;
  if (![AFClient parseAddr:addr defaultPort:AF_DEFAULT_PORT host:&host port:&port]) {
    resp.clientError = AFClientErrBadAddr;
    resp.errorMessage = AFCliLoc(@"地址格式不对", @"Invalid address format");
    return resp;
  }
  BOOL timedOut = NO;
  int fd = AFConnectTcp(host, port, connectMs, &timedOut);
  if (fd < 0) {
    resp.clientError = timedOut ? AFClientErrTimeout : AFClientErrConnect;
    resp.errorMessage = timedOut
        ? AFCliLoc(@"连接超时", @"Connection timed out")
        : AFCliLoc(@"连不上这台电脑", @"Could not reach this computer");
    return resp;
  }

  AFEnsurePsaInit();
  mbedtls_ssl_context ssl;
  mbedtls_ssl_config conf;
  mbedtls_entropy_context entropy;
  mbedtls_ctr_drbg_context drbg;
  mbedtls_ssl_init(&ssl);
  mbedtls_ssl_config_init(&conf);
  mbedtls_entropy_init(&entropy);
  mbedtls_ctr_drbg_init(&drbg);

  af_bio_ctx_st bio = {
    .fd = fd,
    .deadlineMs = AFMonotonicMs() + ((connectMs > 0) ? connectMs : 3000u),
  };
  int rc = AFSetupAndHandshakeSsl(&ssl, &conf, &entropy, &drbg, &bio);
  if (rc != 0) {
    resp.clientError = (rc == MBEDTLS_ERR_SSL_TIMEOUT) ? AFClientErrTimeout : AFClientErrTls;
    resp.errorMessage = AFCliLoc(@"安全连接失败", @"Secure connection failed");
  } else {
    [self _exchangeHttpOnSsl:&ssl bio:&bio addr:addr method:method path:path token:token
         expectedFingerprint:expectedFpHex rawBody:rawBody contentType:contentType
                 readTimeout:readMs response:resp];
  }
  (void)mbedtls_ssl_close_notify(&ssl);
  mbedtls_ssl_free(&ssl);
  mbedtls_ssl_config_free(&conf);
  mbedtls_ctr_drbg_free(&drbg);
  mbedtls_entropy_free(&entropy);
  close(fd);
  return resp;
}

- (AFClientResponse *)requestMethod:(NSString *)method path:(NSString *)path
                              addrs:(NSArray<NSString *> *)addrs token:(nullable NSString *)token
                expectedFingerprint:(nullable NSString *)expectedFpHex
                           jsonBody:(nullable NSDictionary<NSString *, id> *)body
                     connectTimeout:(uint32_t)connectMs readTimeout:(uint32_t)readMs {
  NSMutableData *jsonBuf = nil;
  if (body != nil) {
    NSOutputStream *os = [NSOutputStream outputStreamToMemory];
    [os open];
    [NSJSONSerialization writeJSONObject:body toStream:os options:0 error:NULL];
    [os close];
    id written = [os propertyForKey:NSStreamDataWrittenToMemoryStreamKey];
    if ([written isKindOfClass:[NSMutableData class]]) jsonBuf = (NSMutableData *)written;
    else if ([written isKindOfClass:[NSData class]]) jsonBuf = [NSMutableData dataWithData:(NSData *)written];
  }
  AFClientResponse *resp = [self requestMethod:method path:path addrs:addrs token:token
                           expectedFingerprint:expectedFpHex rawBody:jsonBuf
                                   contentType:(jsonBuf != nil ? @"application/json" : nil)
                                connectTimeout:connectMs readTimeout:readMs];
  if (jsonBuf.length > 0) mbedtls_platform_zeroize(jsonBuf.mutableBytes, jsonBuf.length);
  return resp;
}

- (AFClientResponse *)requestMethod:(NSString *)method path:(NSString *)path
                              addrs:(NSArray<NSString *> *)addrs token:(nullable NSString *)token
                expectedFingerprint:(nullable NSString *)expectedFpHex
                            rawBody:(nullable NSData *)rawBody
                        contentType:(nullable NSString *)contentType
                     connectTimeout:(uint32_t)connectMs readTimeout:(uint32_t)readMs {
  NSMutableSet<NSString *> *wrongSet = [NSMutableSet set];
  AFClientResponse *lastResp = nil;
  NSUInteger total = addrs.count;
  for (NSUInteger i = 0; i < total; i++) {
    NSString *addr = addrs[i];
    uint32_t effConnectMs = connectMs;
    if (total > 1 && (i + 1 < total) && AFIsLinkLocalAddr(addr)) {
      if (effConnectMs == 0 || effConnectMs > 450u) effConnectMs = 450u;
    }
    AFClientResponse *r = [self _performSingleAddr:addr method:method path:path token:token
                               expectedFingerprint:expectedFpHex rawBody:rawBody
                                       contentType:contentType
                                    connectTimeout:effConnectMs readTimeout:readMs];
    if (r.clientError == AFClientErrNone) {
      r.wrongMacAddrs = [wrongSet copy];
      return r;
    }
    if (r.clientError == AFClientErrWrongMac) [wrongSet addObject:addr];
    lastResp = r;
  }
  if (lastResp == nil) {
    lastResp = [[AFClientResponse alloc] init];
    lastResp.clientError = AFClientErrBadAddr;
    lastResp.errorMessage = AFCliLoc(@"没有可用地址", @"No available host addresses");
  }
  lastResp.wrongMacAddrs = [wrongSet copy];
  return lastResp;
}

- (BOOL)probeTcpAddr:(NSString *)addr defaultPort:(uint16_t)port timeoutMs:(uint32_t)timeoutMs {
  NSString *host = nil;
  uint16_t ignoredPort = 0;
  if (![AFClient parseAddr:addr defaultPort:port host:&host port:&ignoredPort] || host.length == 0) {
    return NO;
  }
  BOOL timedOut = NO;
  int fd = AFConnectTcp(host, port, timeoutMs, &timedOut);
  if (fd >= 0) {
    close(fd);
    return YES;
  }
  return NO;
}

@end
