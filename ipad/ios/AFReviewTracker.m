/**
 ******************************************************************************
 * @file    AFReviewTracker.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   留存用户原生 App Store 好评资格追踪器实现（从 AFStore 迁出）。
 ******************************************************************************
 */

#import "AFReviewTracker.h"

static NSString *const kAFRevFirstSeenKey = @"afar.review.firstSeenSec";
static NSString *const kAFRevSuccessCntKey = @"afar.review.successCount";
static NSString *const kAFRevActiveDaysKey = @"afar.review.activeDays";
static NSString *const kAFRevLastPromptSecKey = @"afar.review.lastPromptSec";
static NSString *const kAFRevLastPromptVerKey = @"afar.review.lastPromptVersion";

static const uint64_t kAFRevMinAgeSec = 7ULL * 86400ULL;
static const NSUInteger kAFRevMinDistinctDays = 3u;
static const NSInteger kAFRevMinSuccessCount = 5;
static const uint64_t kAFRevCooldownSec = 90ULL * 86400ULL;

@implementation AFReviewTracker {
  NSUserDefaults *_defaults;
}

- (instancetype)init
{
  return [self initWithDefaults:[NSUserDefaults standardUserDefaults]];
}

- (instancetype)initWithDefaults:(NSUserDefaults *)defaults
{
  self = [super init];
  if (self)
  {
    _defaults = defaults ?: [NSUserDefaults standardUserDefaults];
  }
  return self;
}

- (void)recordLaunchAtSec:(uint64_t)nowSec
{
  if (nowSec == 0u) return;
  @synchronized(self)
  {
    NSNumber *first = [_defaults objectForKey:kAFRevFirstSeenKey];
    if (![first isKindOfClass:[NSNumber class]] || first.unsignedLongLongValue == 0u)
    {
      [_defaults setObject:@(nowSec) forKey:kAFRevFirstSeenKey];
    }
  }
}

- (BOOL)_isEligibleLockedAtSec:(uint64_t)nowSec appVersion:(NSString *)appVersion
{
  if (nowSec == 0u || appVersion.length == 0) return NO;
  NSNumber *firstObj = [_defaults objectForKey:kAFRevFirstSeenKey];
  uint64_t firstSec = [firstObj isKindOfClass:[NSNumber class]] ? firstObj.unsignedLongLongValue : 0u;
  if (firstSec == 0u || nowSec < firstSec + kAFRevMinAgeSec) return NO;

  NSInteger cnt = [_defaults integerForKey:kAFRevSuccessCntKey];
  NSArray *rawDays = [_defaults arrayForKey:kAFRevActiveDaysKey];
  NSUInteger distinctDays = 0u;
  for (id item in rawDays)
  {
    if ([item isKindOfClass:[NSNumber class]]) distinctDays++;
  }
  if (distinctDays < kAFRevMinDistinctDays || cnt < kAFRevMinSuccessCount) return NO;

  NSString *lastVer = [_defaults stringForKey:kAFRevLastPromptVerKey];
  if (lastVer.length > 0 && [lastVer isEqualToString:appVersion]) return NO;

  NSNumber *lastSecObj = [_defaults objectForKey:kAFRevLastPromptSecKey];
  uint64_t lastSec = [lastSecObj isKindOfClass:[NSNumber class]] ? lastSecObj.unsignedLongLongValue : 0u;
  if (lastSec > 0u && nowSec < lastSec + kAFRevCooldownSec) return NO;
  return YES;
}

- (BOOL)isEligibleForPromptAtSec:(uint64_t)nowSec appVersion:(NSString *)appVersion
{
  @synchronized(self)
  {
    return [self _isEligibleLockedAtSec:nowSec appVersion:appVersion];
  }
}

- (BOOL)recordSuccessfulSessionAtSec:(uint64_t)nowSec appVersion:(NSString *)appVersion
{
  if (nowSec == 0u || appVersion.length == 0) return NO;
  @synchronized(self)
  {
    NSNumber *firstObj = [_defaults objectForKey:kAFRevFirstSeenKey];
    uint64_t firstSec = [firstObj isKindOfClass:[NSNumber class]] ? firstObj.unsignedLongLongValue : 0u;
    if (firstSec == 0u)
    {
      firstSec = nowSec;
      [_defaults setObject:@(firstSec) forKey:kAFRevFirstSeenKey];
    }

    NSInteger cnt = [_defaults integerForKey:kAFRevSuccessCntKey] + 1;
    [_defaults setInteger:cnt forKey:kAFRevSuccessCntKey];

    NSNumber *dayNum = @(nowSec / 86400ULL);
    NSArray *rawDays = [_defaults arrayForKey:kAFRevActiveDaysKey];
    NSMutableArray<NSNumber *> *days = [NSMutableArray array];
    for (id item in rawDays)
    {
      if ([item isKindOfClass:[NSNumber class]]) [days addObject:(NSNumber *)item];
    }
    if (![days containsObject:dayNum])
    {
      [days addObject:dayNum];
      if (days.count > 16u) [days removeObjectsInRange:NSMakeRange(0u, days.count - 16u)];
      [_defaults setObject:[days copy] forKey:kAFRevActiveDaysKey];
    }

    return [self _isEligibleLockedAtSec:nowSec appVersion:appVersion];
  }
}

- (void)markPromptedAtSec:(uint64_t)nowSec appVersion:(NSString *)appVersion
{
  if (nowSec == 0u || appVersion.length == 0) return;
  @synchronized(self)
  {
    [_defaults setObject:@(nowSec) forKey:kAFRevLastPromptSecKey];
    [_defaults setObject:appVersion forKey:kAFRevLastPromptVerKey];
  }
}

@end
