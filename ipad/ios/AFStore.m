/**
 ******************************************************************************
 * @file    AFStore.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 端 macs.json 原子持久化（{"macs":[...]}，0600）与 Keychain 存取实现。
 ******************************************************************************
 */

#include "af_ipad_core.h"

#include <fcntl.h>
#include <mbedtls/platform_util.h>
#include <sys/stat.h>
#include <unistd.h>

#import "AFStore.h"
#import <Security/Security.h>

NSString *const kAFChroma444SrcAuto = @"auto";
NSString *const kAFChroma444SrcUser = @"user";
NSString *const kAFChroma444SrcFallback = @"fallback";

static BOOL g_bAfAutoChroma444 = NO;
static NSString *const kAFDefaultKeychainService = @"com.afar.ipad";
static NSString *const kAFGlobalModeDaily = @"daily";
static NSString *const kAFGlobalModeProDraw = @"prodraw";

static NSString *AFNormalizeChroma444Src(id _Nullable obj, BOOL raw444) {
  if ([obj isKindOfClass:[NSString class]]) {
    NSString *s = (NSString *)obj;
    if ([s isEqualToString:kAFChroma444SrcAuto]) { return kAFChroma444SrcAuto; }
    if ([s isEqualToString:kAFChroma444SrcUser]) { return kAFChroma444SrcUser; }
    if ([s isEqualToString:kAFChroma444SrcFallback]) { return kAFChroma444SrcFallback; }
  }
  return raw444 ? kAFChroma444SrcUser : kAFChroma444SrcAuto;
}

static NSString *AFNormalizeGlobalMode(id _Nullable obj) {
  if ([obj isKindOfClass:[NSString class]]) {
    NSString *s = (NSString *)obj;
    if ([s isEqualToString:kAFGlobalModeProDraw]) { return kAFGlobalModeProDraw; }
    if ([s isEqualToString:kAFGlobalModeDaily]) { return kAFGlobalModeDaily; }
  }
  return kAFGlobalModeDaily;
}

static NSString * _Nullable AFNormalizeHostOs(id _Nullable obj) {
  if (![obj isKindOfClass:[NSString class]]) {
    return nil;
  }
  NSString *s = [(NSString *)obj lowercaseString];
  if ([s isEqualToString:@"macos"]) {
    return @"macos";
  }
  if ([s isEqualToString:@"windows"]) {
    return @"windows";
  }
  if ([s isEqualToString:@"linux"]) {
    return @"linux";
  }
  return nil;
}

static NSArray<NSString *> *AFSanitizeStringArray(id obj)
{
  if (![obj isKindOfClass:[NSArray class]])
  {
    return @[];
  }
  NSMutableArray<NSString *> *outArr = [NSMutableArray array];
  for (id item in (NSArray *)obj)
  {
    if ([item isKindOfClass:[NSString class]] && [(NSString *)item length] > 0)
    {
      [outArr addObject:(NSString *)item];
    }
  }
  return [outArr copy];
}

static uint64_t AFUInt64Value(id obj)
{
  if ([obj isKindOfClass:[NSNumber class]])
  {
    long long v = [(NSNumber *)obj longLongValue];
    return (v > 0) ? (uint64_t)v : 0ULL;
  }
  return 0ULL;
}

@implementation AFMacEntry

+ (void)setAutoChroma444Capable:(BOOL)capable { g_bAfAutoChroma444 = capable; }
+ (BOOL)autoChroma444Capable { return g_bAfAutoChroma444; }

- (instancetype)init
{
  self = [super init];
  if (self)
  {
    _macId = @"";
    _name = @"";
    _addrs = @[];
    _fingerprint = @"";
    _user = @"";
    _filevault = NO;
    _sshHostKeys = @[];
    _awaitingLoginSince = 0;
    _lastUsed = 0;
    _chroma444 = g_bAfAutoChroma444;
    _chroma444Src = kAFChroma444SrcAuto;
    _micEnabled = YES;
    _mode = kAFGlobalModeDaily;
    _hostOs = nil;
  }
  return self;
}

- (void)setChroma444:(BOOL)chroma444
{
  _chroma444 = chroma444;
  _chroma444Src = kAFChroma444SrcUser;
}
- (void)setMode:(NSString *)mode { _mode = AFNormalizeGlobalMode(mode); }
- (void)setHostOs:(nullable NSString *)hostOs { _hostOs = AFNormalizeHostOs(hostOs); }

- (id)copyWithZone:(NSZone *)zone {
  AFMacEntry *copy = [[[self class] allocWithZone:zone] init];
  copy.macId = self.macId; copy.name = self.name; copy.addrs = self.addrs;
  copy.fingerprint = self.fingerprint; copy.user = self.user; copy.filevault = self.filevault;
  copy.sshHostKeys = self.sshHostKeys; copy.awaitingLoginSince = self.awaitingLoginSince;
  copy.lastUsed = self.lastUsed;
  copy.chroma444 = self.chroma444;
  copy.chroma444Src = self.chroma444Src;
  copy.micEnabled = self.micEnabled; copy.mode = self.mode; copy.hostOs = self.hostOs;
  return copy;
}

- (BOOL)canRemoteUnlock { return (self.user.length > 0 && self.sshHostKeys.count > 0); }

- (NSDictionary<NSString *, id> *)toJSONDictionary {
  NSMutableDictionary<NSString *, id> *d = [NSMutableDictionary dictionaryWithDictionary:@{
    @"id": self.macId ?: @"", @"name": self.name ?: @"", @"addrs": self.addrs ?: @[],
    @"fingerprint": self.fingerprint ?: @"", @"user": self.user ?: @"", @"filevault": @(self.filevault),
    @"ssh_host_keys": self.sshHostKeys ?: @[], @"awaiting_login_since": @(self.awaitingLoginSince),
    @"last_used": @(self.lastUsed), @"chroma444": @(self.chroma444),
    @"chroma444_src": self.chroma444Src ?: kAFChroma444SrcAuto,
    @"mic_enabled": @(self.micEnabled), @"mode": AFNormalizeGlobalMode(self.mode),
  }];
  if (self.hostOs.length > 0) { d[@"host_os"] = self.hostOs; }
  return [d copy];
}

+ (nullable instancetype)fromJSONDictionary:(NSDictionary<NSString *, id> *)dict
{
  if (![dict isKindOfClass:[NSDictionary class]])
  {
    return nil;
  }
  id rawId = dict[@"id"];
  if (![rawId isKindOfClass:[NSString class]] || [(NSString *)rawId length] == 0)
  {
    return nil;
  }
  AFMacEntry *entry = [[AFMacEntry alloc] init];
  entry.macId = (NSString *)rawId;
  entry.name = [dict[@"name"] isKindOfClass:[NSString class]] ? dict[@"name"] : @"Mac";
  entry.addrs = AFSanitizeStringArray(dict[@"addrs"]);
  entry.fingerprint = [dict[@"fingerprint"] isKindOfClass:[NSString class]]
                          ? [(NSString *)dict[@"fingerprint"] lowercaseString]
                          : @"";
  entry.user = [dict[@"user"] isKindOfClass:[NSString class]] ? dict[@"user"] : @"";
  entry.filevault = [dict[@"filevault"] isKindOfClass:[NSNumber class]]
                        ? [(NSNumber *)dict[@"filevault"] boolValue]
                        : NO;
  entry.sshHostKeys = AFSanitizeStringArray(dict[@"ssh_host_keys"]);
  entry.awaitingLoginSince = AFUInt64Value(dict[@"awaiting_login_since"]);
  entry.lastUsed = AFUInt64Value(dict[@"last_used"]);
  BOOL raw444 = [dict[@"chroma444"] isKindOfClass:[NSNumber class]]
                    ? [(NSNumber *)dict[@"chroma444"] boolValue]
                    : NO;
  NSString *src = AFNormalizeChroma444Src(dict[@"chroma444_src"], raw444);
  entry.chroma444 = [src isEqualToString:kAFChroma444SrcAuto] ? g_bAfAutoChroma444 : raw444;
  entry.chroma444Src = src;
  entry.micEnabled = [dict[@"mic_enabled"] isKindOfClass:[NSNumber class]]
                         ? [(NSNumber *)dict[@"mic_enabled"] boolValue]
                         : YES;
  entry.mode = AFNormalizeGlobalMode(dict[@"mode"]);
  entry.hostOs = AFNormalizeHostOs(dict[@"host_os"]);
  return entry;
}

@end

@implementation AFSystemKeychain

- (instancetype)init
{
  return [self initWithService:kAFDefaultKeychainService];
}

- (instancetype)initWithService:(NSString *)service
{
  self = [super init];
  if (self)
  {
    _service = [service copy];
  }
  return self;
}

- (NSMutableDictionary<NSString *, id> *)baseQueryForKey:(NSString *)key
{
  return [@{
    (__bridge id)kSecClass: (__bridge id)kSecClassGenericPassword,
    (__bridge id)kSecAttrService: self.service,
    (__bridge id)kSecAttrAccount: key,
  } mutableCopy];
}

- (nullable NSString *)secretForKey:(NSString *)key
{
  if (key.length == 0)
  {
    return nil;
  }
  NSMutableDictionary *query = [self baseQueryForKey:key];
  query[(__bridge id)kSecReturnData] = @YES;
  query[(__bridge id)kSecMatchLimit] = (__bridge id)kSecMatchLimitOne;

  CFTypeRef result = NULL;
  OSStatus st = SecItemCopyMatching((__bridge CFDictionaryRef)query, &result);
  if (st != errSecSuccess || result == NULL)
  {
    return nil;
  }
  NSData *data = CFBridgingRelease(result);
  if (![data isKindOfClass:[NSData class]])
  {
    return nil;
  }
  return [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
}

- (BOOL)setSecret:(NSString *)secret forKey:(NSString *)key error:(NSError **)error
{
  if (key.length == 0)
  {
    return NO;
  }
  NSData *raw = [secret dataUsingEncoding:NSUTF8StringEncoding];
  if (!raw)
  {
    return NO;
  }
  NSMutableDictionary *query = [self baseQueryForKey:key];
  NSDictionary *update = @{
    (__bridge id)kSecValueData: raw,
    (__bridge id)kSecAttrAccessible: (__bridge id)kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly,
  };
  OSStatus st = SecItemUpdate((__bridge CFDictionaryRef)query, (__bridge CFDictionaryRef)update);
  if (st == errSecSuccess)
  {
    return YES;
  }
  if (st != errSecItemNotFound)
  {
    /* 兼容老版 SecAccessControl 冲突项：先删再增 */
    SecItemDelete((__bridge CFDictionaryRef)query);
  }
  NSMutableDictionary *addItem = [self baseQueryForKey:key];
  addItem[(__bridge id)kSecValueData] = raw;
  addItem[(__bridge id)kSecAttrAccessible] =
      (__bridge id)kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly;
  st = SecItemAdd((__bridge CFDictionaryRef)addItem, NULL);
  if (st != errSecSuccess && error != NULL)
  {
    *error = [NSError errorWithDomain:NSOSStatusErrorDomain code:st userInfo:nil];
  }
  return (st == errSecSuccess);
}

- (BOOL)deleteSecretForKey:(NSString *)key
{
  if (key.length == 0)
  {
    return NO;
  }
  NSMutableDictionary *query = [self baseQueryForKey:key];
  OSStatus st = SecItemDelete((__bridge CFDictionaryRef)query);
  return (st == errSecSuccess || st == errSecItemNotFound);
}

@end

@implementation AFMemoryKeychain
{
  NSMutableDictionary<NSString *, NSString *> *_map;
  dispatch_queue_t _queue;
}

- (instancetype)init
{
  self = [super init];
  if (self)
  {
    _map = [NSMutableDictionary dictionary];
    _queue = dispatch_queue_create("com.afar.ipad.memkeychain", DISPATCH_QUEUE_SERIAL);
  }
  return self;
}

- (nullable NSString *)secretForKey:(NSString *)key
{
  if (key.length == 0)
  {
    return nil;
  }
  __block NSString *val = nil;
  dispatch_sync(_queue, ^{
    val = [self->_map[key] copy];
  });
  return val;
}

- (BOOL)setSecret:(NSString *)secret forKey:(NSString *)key error:(NSError **)error
{
  (void)error;
  if (key.length == 0)
  {
    return NO;
  }
  dispatch_sync(_queue, ^{
    self->_map[key] = [secret copy];
  });
  return YES;
}

- (BOOL)deleteSecretForKey:(NSString *)key
{
  if (key.length == 0)
  {
    return NO;
  }
  dispatch_sync(_queue, ^{
    [self->_map removeObjectForKey:key];
  });
  return YES;
}

@end

@implementation AFStore
{
  dispatch_queue_t _queue;
  NSMutableArray<AFMacEntry *> *_entries;
  NSString *_globalMode;
}

+ (NSString *)defaultFilePath
{
  NSArray<NSString *> *paths =
      NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES);
  NSString *base = paths.firstObject ?: NSTemporaryDirectory();
  NSString *dir = [base stringByAppendingPathComponent:([[NSBundle mainBundle] bundleIdentifier] ?: @"com.example.afar")];
  return [dir stringByAppendingPathComponent:@"macs.json"];
}

+ (NSString *)tokenKeyForId:(NSString *)macId
{
  return [NSString stringWithFormat:@"token.%@", macId ?: @""];
}

+ (NSString *)passwordKeyForId:(NSString *)macId
{
  return [NSString stringWithFormat:@"password.%@", macId ?: @""];
}

- (instancetype)init
{
  return [self initWithFilePath:[AFStore defaultFilePath]];
}

- (instancetype)initWithFilePath:(NSString *)filePath
{
  self = [super init];
  if (self)
  {
    _filePath = [filePath copy];
    _queue = dispatch_queue_create("com.afar.ipad.store", DISPATCH_QUEUE_SERIAL);
    _entries = [NSMutableArray array];
    _globalMode = kAFGlobalModeDaily;
    [self reload];
  }
  return self;
}

- (void)reload
{
  dispatch_sync(_queue, ^{
    [self _loadLocked];
  });
}

- (void)_loadLocked
{
  [_entries removeAllObjects];
  _globalMode = kAFGlobalModeDaily;
  NSData *data = [NSData dataWithContentsOfFile:self.filePath];
  if (data.length == 0)
  {
    return;
  }
  NSError *err = nil;
  id parsed = [NSJSONSerialization JSONObjectWithData:data options:0 error:&err];
  if (err != nil || ![parsed isKindOfClass:[NSDictionary class]])
  {
    return;
  }
  NSDictionary *root = (NSDictionary *)parsed;
  _globalMode = AFNormalizeGlobalMode(root[@"global_mode"]);
  id macsObj = root[@"macs"];
  if (![macsObj isKindOfClass:[NSArray class]])
  {
    return;
  }
  for (id item in (NSArray *)macsObj)
  {
    AFMacEntry *entry = [AFMacEntry fromJSONDictionary:item];
    if (entry != nil)
    {
      if ([item isKindOfClass:[NSDictionary class]] && ((NSDictionary *)item)[@"mode"] == nil)
      {
        entry.mode = _globalMode;
      }
      [_entries addObject:entry];
    }
  }
}

- (BOOL)_writeLocked
{
  NSString *dir = [self.filePath stringByDeletingLastPathComponent];
  NSFileManager *fm = [NSFileManager defaultManager];
  NSError *err = nil;
  if (![fm createDirectoryAtPath:dir
          withIntermediateDirectories:YES
                           attributes:@{NSFilePosixPermissions: @(0700)}
                                error:&err])
  {
    return NO;
  }

  NSMutableArray<NSDictionary *> *arr = [NSMutableArray arrayWithCapacity:_entries.count];
  for (AFMacEntry *e in _entries)
  {
    [arr addObject:[e toJSONDictionary]];
  }
  NSDictionary *rootObj = @{
    @"global_mode": _globalMode ?: kAFGlobalModeDaily,
    @"macs": arr,
  };
  NSData *json = [NSJSONSerialization dataWithJSONObject:rootObj
                                                 options:NSJSONWritingPrettyPrinted
                                                   error:&err];
  if (!json)
  {
    return NO;
  }

  NSString *tmpPath =
      [self.filePath stringByAppendingFormat:@".tmp.%d.%u", (int)getpid(), arc4random()];
  const char *cTmp = tmpPath.fileSystemRepresentation;
  const char *cDst = self.filePath.fileSystemRepresentation;
  int fd = open(cTmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0)
  {
    return NO;
  }
  BOOL ok = [self _writeAllFd:fd data:json];
  if (ok)
  {
    (void)fchmod(fd, 0600);
    (void)fsync(fd);
  }
  close(fd);
  if (!ok || rename(cTmp, cDst) != 0)
  {
    unlink(cTmp);
    return NO;
  }
  return YES;
}

- (BOOL)_writeAllFd:(int)fd data:(NSData *)data
{
  const uint8_t *ptr = (const uint8_t *)data.bytes;
  size_t left = (size_t)data.length;
  while (left > 0)
  {
    ssize_t n = write(fd, ptr, left);
    if (n < 0)
    {
      if (errno == EINTR)
      {
        continue;
      }
      return NO;
    }
    ptr += (size_t)n;
    left -= (size_t)n;
  }
  return YES;
}

- (NSArray<AFMacEntry *> *)allEntries
{
  __block NSArray<AFMacEntry *> *snapshot = nil;
  dispatch_sync(_queue, ^{
    NSMutableArray<AFMacEntry *> *copy = [NSMutableArray arrayWithCapacity:self->_entries.count];
    for (AFMacEntry *e in self->_entries)
    {
      [copy addObject:[e copy]];
    }
    snapshot = [copy copy];
  });
  return snapshot ?: @[];
}

- (nullable AFMacEntry *)entryForId:(NSString *)macId
{
  if (macId.length == 0)
  {
    return nil;
  }
  __block AFMacEntry *found = nil;
  dispatch_sync(_queue, ^{
    for (AFMacEntry *e in self->_entries)
    {
      if ([e.macId isEqualToString:macId])
      {
        found = [e copy];
        break;
      }
    }
  });
  return found;
}

- (nullable AFMacEntry *)entryForFingerprint:(NSString *)fingerprint
{
  if (fingerprint.length == 0)
  {
    return nil;
  }
  NSString *target = [fingerprint lowercaseString];
  __block AFMacEntry *found = nil;
  dispatch_sync(_queue, ^{
    for (AFMacEntry *e in self->_entries)
    {
      if ([[e.fingerprint lowercaseString] isEqualToString:target])
      {
        found = [e copy];
        break;
      }
    }
  });
  return found;
}

- (BOOL)upsertEntry:(AFMacEntry *)entry
{
  if (entry.macId.length == 0)
  {
    return NO;
  }
  __block BOOL ok = NO;
  dispatch_sync(_queue, ^{
    NSUInteger idx = NSNotFound;
    for (NSUInteger i = 0; i < self->_entries.count; i++)
    {
      if ([self->_entries[i].macId isEqualToString:entry.macId])
      {
        idx = i;
        break;
      }
    }
    if (idx != NSNotFound)
    {
      self->_entries[idx] = [entry copy];
    }
    else
    {
      [self->_entries addObject:[entry copy]];
    }
    ok = [self _writeLocked];
  });
  return ok;
}

- (BOOL)updateEntryForId:(NSString *)macId block:(void (^)(AFMacEntry *entry))block
{
  if (macId.length == 0 || block == nil)
  {
    return NO;
  }
  __block BOOL ok = NO;
  dispatch_sync(_queue, ^{
    for (AFMacEntry *live in self->_entries)
    {
      if ([live.macId isEqualToString:macId])
      {
        block(live);
        ok = [self _writeLocked];
        break;
      }
    }
  });
  return ok;
}

- (BOOL)removeEntryForId:(NSString *)macId {
  if (macId.length == 0) return NO;
  __block BOOL ok = NO;
  dispatch_sync(_queue, ^{
    NSMutableIndexSet *drop = [NSMutableIndexSet indexSet];
    for (NSUInteger i = 0; i < self->_entries.count; i++) {
      if ([self->_entries[i].macId isEqualToString:macId]) [drop addIndex:i];
    }
    [self->_entries removeObjectsAtIndexes:drop];
    ok = [self _writeLocked];
  });
  return ok;
}

- (BOOL)reorderEntriesByIds:(NSArray<NSString *> *)orderedIds {
  if (![orderedIds isKindOfClass:[NSArray class]]) return NO;
  __block BOOL ok = NO;
  dispatch_sync(_queue, ^{
    NSMutableDictionary<NSString *, AFMacEntry *> *byId =
        [NSMutableDictionary dictionaryWithCapacity:self->_entries.count];
    for (AFMacEntry *e in self->_entries) byId[e.macId] = e;
    NSMutableArray<AFMacEntry *> *reordered = [NSMutableArray arrayWithCapacity:self->_entries.count];
    NSMutableSet<NSString *> *seen = [NSMutableSet setWithCapacity:self->_entries.count];
    for (id raw in orderedIds) {
      if (![raw isKindOfClass:[NSString class]]) continue;
      NSString *macId = (NSString *)raw;
      AFMacEntry *hit = byId[macId];
      if (hit != nil && ![seen containsObject:macId]) {
        [reordered addObject:hit];
        [seen addObject:macId];
      }
    }
    for (AFMacEntry *e in self->_entries) {
      if (![seen containsObject:e.macId]) {
        [reordered addObject:e];
        [seen addObject:e.macId];
      }
    }
    [self->_entries setArray:reordered];
    ok = [self _writeLocked];
  });
  return ok;
}

- (BOOL)saveEntries:(NSArray<AFMacEntry *> *)entries {
  __block BOOL ok = NO;
  dispatch_sync(_queue, ^{
    [self->_entries removeAllObjects];
    for (AFMacEntry *e in entries) [self->_entries addObject:[e copy]];
    ok = [self _writeLocked];
  });
  return ok;
}

- (NSString *)globalMode
{
  __block NSString *mode = nil;
  dispatch_sync(_queue, ^{
    mode = [self->_globalMode copy];
  });
  return mode ?: kAFGlobalModeDaily;
}

- (BOOL)setGlobalMode:(NSString *)mode
{
  NSString *norm = AFNormalizeGlobalMode(mode);
  __block BOOL ok = NO;
  dispatch_sync(_queue, ^{
    self->_globalMode = norm;
    ok = [self _writeLocked];
  });
  return ok;
}

@end
