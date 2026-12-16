/**
 ******************************************************************************
 * @file    AFStore.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 端持久化存储（macs.json 根对象 {"macs":[...]}）与 Keychain 抽象接口。
 ******************************************************************************
 */

#ifndef AF_STORE_H
#define AF_STORE_H

#import <Foundation/Foundation.h>
#import "AFReviewTracker.h"

NS_ASSUME_NONNULL_BEGIN

FOUNDATION_EXPORT NSString *const kAFChroma444SrcAuto;
FOUNDATION_EXPORT NSString *const kAFChroma444SrcUser;
FOUNDATION_EXPORT NSString *const kAFChroma444SrcFallback;

/**
 * @brief 单台已配对 Mac 的本地持久化记录（与老版 macs.json 9 字段 1:1 对齐）。
 */
@interface AFMacEntry : NSObject <NSCopying>

@property (nonatomic, copy) NSString *macId;
@property (nonatomic, copy) NSString *name;
@property (nonatomic, copy) NSArray<NSString *> *addrs;
@property (nonatomic, copy) NSString *fingerprint;
@property (nonatomic, copy) NSString *user;
@property (nonatomic, assign) BOOL filevault;
@property (nonatomic, copy) NSArray<NSString *> *sshHostKeys;
@property (nonatomic, assign) uint64_t awaitingLoginSince;
@property (nonatomic, assign) uint64_t lastUsed;
@property (nonatomic, assign) BOOL chroma444;
@property (nonatomic, copy) NSString *chroma444Src;
@property (nonatomic, assign) BOOL micEnabled;
@property (nonatomic, copy) NSString *mode;
@property (nonatomic, copy, nullable) NSString *hostOs;

+ (void)setAutoChroma444Capable:(BOOL)capable;
+ (BOOL)autoChroma444Capable;
- (BOOL)canRemoteUnlock;
- (NSDictionary<NSString *, id> *)toJSONDictionary;
+ (nullable instancetype)fromJSONDictionary:(NSDictionary<NSString *, id> *)dict;

@end

/**
 * @brief Keychain 存取抽象协议（生产用 AFSystemKeychain，测试用 AFMemoryKeychain）。
 */
@protocol AFKeychainStore <NSObject>

- (nullable NSString *)secretForKey:(NSString *)key;
- (BOOL)setSecret:(NSString *)secret forKey:(NSString *)key error:(NSError *_Nullable *_Nullable)error;
- (BOOL)deleteSecretForKey:(NSString *)key;

@end

/**
 * @brief iOS/macOS 系统钥匙串实现（service = "com.afar.ipad"，兼容旧 SecAccessControl 覆盖写）。
 */
@interface AFSystemKeychain : NSObject <AFKeychainStore>

@property (nonatomic, copy, readonly) NSString *service;

- (instancetype)init;
- (instancetype)initWithService:(NSString *)service;

@end

/**
 * @brief 内存钥匙串实现（供单元测试隔离运行，零污染宿主钥匙串）。
 */
@interface AFMemoryKeychain : NSObject <AFKeychainStore>

@end

/**
 * @brief macs.json 原子持久化管理器（线程安全串行访问，0600 原子写）。
 */
@interface AFStore : NSObject

@property (nonatomic, copy, readonly) NSString *filePath;

+ (NSString *)defaultFilePath;
- (instancetype)init;
- (instancetype)initWithFilePath:(NSString *)filePath;

- (NSArray<AFMacEntry *> *)allEntries;
- (nullable AFMacEntry *)entryForId:(NSString *)macId;
- (nullable AFMacEntry *)entryForFingerprint:(NSString *)fingerprint;
- (BOOL)upsertEntry:(AFMacEntry *)entry;
- (BOOL)updateEntryForId:(NSString *)macId block:(void (^)(AFMacEntry *entry))block;
- (BOOL)removeEntryForId:(NSString *)macId;
- (BOOL)reorderEntriesByIds:(NSArray<NSString *> *)orderedIds;
- (BOOL)saveEntries:(NSArray<AFMacEntry *> *)entries;
- (void)reload;

- (NSString *)globalMode;
- (BOOL)setGlobalMode:(NSString *)mode;

+ (NSString *)tokenKeyForId:(NSString *)macId;
+ (NSString *)passwordKeyForId:(NSString *)macId;

@end

NS_ASSUME_NONNULL_END

#endif /* AF_STORE_H */
