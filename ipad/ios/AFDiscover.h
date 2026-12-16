/**
 ******************************************************************************
 * @file    AFDiscover.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 端局域网 Bonjour（_afar._tcp）发现服务头文件。
 ******************************************************************************
 */

#ifndef AF_DISCOVER_H
#define AF_DISCOVER_H

#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

/**
 * @brief Bonjour 发现的单台 Mac 服务条目（含最多 6 个去重地址）。
 */
@interface AFDiscoveredMac : NSObject

@property (nonatomic, copy) NSString *name;
@property (nonatomic, copy) NSArray<NSString *> *addrs;

- (NSString *)primaryAddr;
- (NSDictionary<NSString *, id> *)toJSONDictionary;

@end

/**
 * @brief Bonjour 发现协议（便于 XCTest 注入 Mock）。
 */
@protocol AFDiscoverProtocol <NSObject>

- (NSArray<AFDiscoveredMac *> *)discoverWithTimeoutMs:(uint32_t)timeoutMs;

@end

/**
 * @brief 基于 dns_sd 的 _afar._tcp 局域网发现实现。
 */
@interface AFDiscover : NSObject <AFDiscoverProtocol>

@property (nonatomic, copy) NSString *serviceType;

- (instancetype)init;
- (instancetype)initWithServiceType:(NSString *)serviceType;

+ (NSArray<NSString *> *)dedupAndMergeAddrs:(NSArray<NSString *> *)candidates
                                   maxCount:(NSUInteger)maxCount;

@end

NS_ASSUME_NONNULL_END

#endif /* AF_DISCOVER_H */
