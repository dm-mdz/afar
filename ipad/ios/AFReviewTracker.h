/**
 ******************************************************************************
 * @file    AFReviewTracker.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   留存用户原生 App Store 好评资格追踪器接口（从 AFStore 迁出）。
 ******************************************************************************
 */

#ifndef AF_REVIEW_TRACKER_H
#define AF_REVIEW_TRACKER_H

#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

/**
 * @brief 留存用户原生 App Store 好评资格追踪器（仅面向稳定使用一段时间的回头用户）。
 *        规则：首次使用满 7 天 + 跨 ≥ 3 个自然日 + 累计成功连接 ≥ 5 次 + 每版至多 1 次 + 间隔 ≥ 90 天。
 */
@interface AFReviewTracker : NSObject

- (instancetype)init;
- (instancetype)initWithDefaults:(NSUserDefaults *)defaults;
- (void)recordLaunchAtSec:(uint64_t)nowSec;
- (BOOL)recordSuccessfulSessionAtSec:(uint64_t)nowSec appVersion:(NSString *)appVersion;
- (BOOL)isEligibleForPromptAtSec:(uint64_t)nowSec appVersion:(NSString *)appVersion;
- (void)markPromptedAtSec:(uint64_t)nowSec appVersion:(NSString *)appVersion;

@end

NS_ASSUME_NONNULL_END

#endif /* AF_REVIEW_TRACKER_H */
