/**
 ******************************************************************************
 * @file    AFClient.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 端 mbedTLS 3.6.8 非阻塞 HTTPS 客户端（SNI "afar.local"、SHA-256 证书固定、
 *          IPv4/IPv6 解析、多地址故障转移与 SSH 端口探测）。
 ******************************************************************************
 */

#ifndef AF_CLIENT_H
#define AF_CLIENT_H

#import <Foundation/Foundation.h>

#ifndef AF_DEFAULT_PORT
#define AF_DEFAULT_PORT 47911u
#endif

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, AFClientErrorCode) {
  AFClientErrNone = 0,
  AFClientErrBadAddr = 1,
  AFClientErrConnect = 2,
  AFClientErrTls = 3,
  AFClientErrWrongMac = 4,
  AFClientErrTimeout = 5,
  AFClientErrHttpParse = 6
};

/**
 * @brief 单次 HTTPS 请求结果（含 HTTP 状态码、原始响应体、叶证书 32B 指纹及命中地址）。
 */
@interface AFClientResponse : NSObject

@property (nonatomic, assign) AFClientErrorCode clientError;
@property (nonatomic, assign) NSInteger httpStatus;
@property (nonatomic, copy, nullable) NSData *bodyData;
@property (nonatomic, copy, nullable) NSString *seenFingerprintHex;
@property (nonatomic, copy, nullable) NSData *seenFingerprintBytes;
@property (nonatomic, copy, nullable) NSString *winningAddr;
@property (nonatomic, copy) NSSet<NSString *> *wrongMacAddrs;
@property (nonatomic, copy, nullable) NSString *errorMessage;

- (nullable id)jsonObject;

@end

/**
 * @brief HTTPS 客户端与 TCP 探测协议（便于 XCTest 注入 Mock）。
 */
@protocol AFClientProtocol <NSObject>

- (AFClientResponse *)requestMethod:(NSString *)method
                               path:(NSString *)path
                              addrs:(NSArray<NSString *> *)addrs
                              token:(nullable NSString *)token
                expectedFingerprint:(nullable NSString *)expectedFpHex
                           jsonBody:(nullable NSDictionary<NSString *, id> *)body
                     connectTimeout:(uint32_t)connectMs
                        readTimeout:(uint32_t)readMs;

- (AFClientResponse *)requestMethod:(NSString *)method
                               path:(NSString *)path
                              addrs:(NSArray<NSString *> *)addrs
                              token:(nullable NSString *)token
                expectedFingerprint:(nullable NSString *)expectedFpHex
                            rawBody:(nullable NSData *)rawBody
                        contentType:(nullable NSString *)contentType
                     connectTimeout:(uint32_t)connectMs
                        readTimeout:(uint32_t)readMs;

- (BOOL)probeTcpAddr:(NSString *)addr
         defaultPort:(uint16_t)port
           timeoutMs:(uint32_t)timeoutMs;

@end

/**
 * @brief mbedTLS 3.6.8 + 非阻塞 POSIX Socket HTTPS 客户端实现。
 */
@interface AFClient : NSObject <AFClientProtocol>

+ (BOOL)parseAddr:(NSString *)addr
      defaultPort:(uint16_t)defaultPort
             host:(NSString *_Nullable *_Nonnull)hostOut
             port:(uint16_t *)portOut;

+ (NSString *)formatHost:(NSString *)host port:(uint16_t)port;
+ (NSString *)hexFromBytes:(const uint8_t *)bytes length:(size_t)len;
+ (BOOL)bytesFromHex:(NSString *)hex outBuf:(uint8_t *)outBuf expectedLen:(size_t)expectedLen;
+ (BOOL)constantTimeEqual:(const uint8_t *)a b:(const uint8_t *)b length:(size_t)len;
+ (NSArray<NSString *> *)prioritizeAddrsForDirect:(NSArray<NSString *> *)addrs;
+ (NSArray<NSString *> *)prioritizeAddrsForDirect:(NSArray<NSString *> *)addrs
                              activeWiredSubnets:(NSArray<NSArray<NSNumber *> *> *)subnets
                                  activeWiredIfs:(NSSet<NSString *> *)wiredIfs;

@end

NS_ASSUME_NONNULL_END

#endif /* AF_CLIENT_H */
