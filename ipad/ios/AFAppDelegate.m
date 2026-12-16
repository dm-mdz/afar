/**
 ******************************************************************************
 * @file    AFAppDelegate.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 端 UIKit 入口（UISceneDelegate、全屏 WKWebView 加载冻结 ipad/ui/ 与 AFShim.js）。
 ******************************************************************************
 */

#include "af_ipad_core.h"

#import <Foundation/Foundation.h>
#import <WebKit/WebKit.h>

#import "AFBridge.h"

#if TARGET_OS_IPHONE
#import <UIKit/UIKit.h>
#import "AFStreamDecoder.h"
#import "AFStreamViewController.h"
#import "Afar-Swift.h"

@interface AFUISchemeHandler : NSObject <WKURLSchemeHandler>
@property (nonatomic, copy) NSURL *uiDir;
@end

@implementation AFUISchemeHandler

static NSString *af_mime_for_ext(NSString *ext) {
  NSString *low = ext.lowercaseString;
  if ([low isEqualToString:@"html"]) return @"text/html; charset=utf-8";
  if ([low isEqualToString:@"css"]) return @"text/css; charset=utf-8";
  if ([low isEqualToString:@"js"]) return @"application/javascript; charset=utf-8";
  if ([low isEqualToString:@"svg"]) return @"image/svg+xml";
  if ([low isEqualToString:@"png"]) return @"image/png";
  return @"application/octet-stream";
}

- (void)webView:(WKWebView *)webView startURLSchemeTask:(id<WKURLSchemeTask>)task {
  (void)webView;
  NSURL *reqUrl = task.request.URL;
  NSString *rel = reqUrl.path ?: @"/index.html";
  if ([rel isEqualToString:@""] || [rel isEqualToString:@"/"]) rel = @"index.html";
  while ([rel hasPrefix:@"/"]) rel = [rel substringFromIndex:1];
  NSURL *base = self.uiDir.URLByStandardizingPath;
  NSURL *target = [[base URLByAppendingPathComponent:rel] URLByStandardizingPath];
  NSString *basePrefix = [base.path stringByAppendingString:@"/"];
  if (!base || !target || ![target.path hasPrefix:basePrefix]) {
    [task didFailWithError:[NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorNoPermissionsToReadFile userInfo:nil]];
    return;
  }
  NSData *data = [NSData dataWithContentsOfURL:target];
  if (!data) {
    [task didFailWithError:[NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorFileDoesNotExist userInfo:nil]];
    return;
  }
  NSDictionary<NSString *, NSString *> *hdrs = @{
    @"Content-Type" : af_mime_for_ext(target.pathExtension),
    @"Content-Length" : [NSString stringWithFormat:@"%lu", (unsigned long)data.length],
    @"Cache-Control" : @"no-store",
  };
  NSHTTPURLResponse *resp = [[NSHTTPURLResponse alloc] initWithURL:reqUrl
                                                        statusCode:200
                                                       HTTPVersion:@"HTTP/1.1"
                                                      headerFields:hdrs];
  [task didReceiveResponse:resp];
  [task didReceiveData:data];
  [task didFinish];
}

- (void)webView:(WKWebView *)webView stopURLSchemeTask:(id<WKURLSchemeTask>)task {
  (void)webView;
  (void)task;
}

@end

@interface AFViewController : UIViewController

@property (nonatomic, strong, readonly) WKWebView *webView;
@property (nonatomic, strong, readonly) AFBridge *bridge;
@property (nonatomic, assign) BOOL initialPageLoaded;
@property (nonatomic, strong, nullable) NSURL *uiDir;
@property (nonatomic, strong, nullable) AFStreamViewController *minimizedStreamVC;

- (void)notifyDidEnterBackground;
- (void)notifyDidBecomeActive;
- (void)terminateActiveStreamForAppExit;

@end

@implementation AFViewController

- (UIStatusBarStyle)preferredStatusBarStyle {
  return UIStatusBarStyleDarkContent;
}

- (void)_configureScreenProviders {
  __weak AFViewController *weakSelf = self;
  _bridge.screenBoundsProvider = ^CGSize {
    __block CGSize sz = CGSizeZero;
    void (^readBounds)(void) = ^{
      UIWindowScene *ws = weakSelf.view.window.windowScene;
      if (ws != nil) sz = ws.screen.nativeBounds.size;
    };
    if ([NSThread isMainThread]) readBounds();
    else dispatch_sync(dispatch_get_main_queue(), readBounds);
    return sz;
  };
  __block NSInteger cachedMaxFps = 0;
  _bridge.screenMaxFpsProvider = ^NSInteger {
    __block NSInteger fps = 0;
    void (^readFps)(void) = ^{
      UIWindowScene *ws = weakSelf.view.window.windowScene;
      if (ws != nil && ws.screen.maximumFramesPerSecond > 0) {
        cachedMaxFps = ws.screen.maximumFramesPerSecond;
      }
      fps = cachedMaxFps;
    };
    if ([NSThread isMainThread]) readFps();
    else dispatch_sync(dispatch_get_main_queue(), readFps);
    return (fps > 0) ? fps : 60;
  };
}

- (void)_abortPendingStreamConfig:(AFStreamSessionConfig *)config
                    onStopSession:(void (^ _Nullable)(void))onStopSession
                        onDismiss:(nullable AFStreamDismissBlock)onDismiss
                          message:(NSString *)msg {
  [config clearSecrets];
  if (onStopSession != nil) { onStopSession(); }
  if (onDismiss != nil) { onDismiss(AFStreamExitError, msg); }
}

- (void)_finishPresentDirectStream:(AFStreamSessionConfig *)config
                         onDismiss:(AFStreamDismissBlock)onDismiss
                   onSwitchProDraw:(void (^ _Nullable)(void))onSwitchProDraw
                     onStopSession:(void (^ _Nullable)(void))onStopSession
                  displayCallbacks:(AFStreamDisplayCallbacks *)displayCallbacks
                          animated:(BOOL)animatedPresent {
  if ([UIApplication sharedApplication].applicationState == UIApplicationStateBackground) {
    NSString *msg = config.useChineseUI ? @"应用已切入后台，已取消直连" : @"App moved to background";
    [self _abortPendingStreamConfig:config onStopSession:onStopSession onDismiss:onDismiss message:msg];
    return;
  }
  if (self.presentedViewController != nil || self.view.window == nil) {
    NSString *msg = config.useChineseUI ? @"当前页面无法打开直连视图" : @"Unable to present stream view";
    [self _abortPendingStreamConfig:config onStopSession:onStopSession onDismiss:onDismiss message:msg];
    return;
  }
  AFStreamViewController *vc = [[AFStreamViewController alloc] initWithConfig:config];
  [config clearSecrets];
  vc.modalPresentationStyle = UIModalPresentationFullScreen;
  vc.onDismiss = onDismiss;
  vc.onRequestSwitchProDraw = onSwitchProDraw;
  vc.onRequestStopSession = onStopSession;
  vc.onFetchDisplays = displayCallbacks.onFetchDisplays;
  vc.onApplyLayout = displayCallbacks.onApplyLayout;
  vc.onFetchSwitchDevices = displayCallbacks.onFetchSwitchDevices;
  vc.onRequestSwitchDevice = displayCallbacks.onRequestSwitchDevice;
  vc.onCancelSwitchDevice = displayCallbacks.onCancelSwitchDevice;
  vc.onSetMicEnabled = displayCallbacks.onSetMicEnabled;
  vc.onSyncClipboardPng = displayCallbacks.onSyncClipboardPng;
  __weak AFViewController *weakSelf = self;
  __weak AFStreamViewController *weakVc = vc;
  vc.onRequestMinimizeToHome = ^{ [weakSelf _minimizeDirectStreamToHome:weakVc]; };
  [self presentViewController:vc animated:animatedPresent completion:nil];
}

- (void)_notifyWebMinimizedToHome:(NSString *)macId {
  NSDictionary *payload = @{@"id": macId ?: @""};
  NSData *jsonData = [NSJSONSerialization dataWithJSONObject:payload options:0 error:nil];
  NSString *jsonStr = jsonData ? [[NSString alloc] initWithData:jsonData encoding:NSUTF8StringEncoding] : @"{}";
  NSString *js = [NSString stringWithFormat:
      @"if (window.__afarDirectMinimized) { window.__afarDirectMinimized(%@); } "
      @"else { document.dispatchEvent(new Event('visibilitychange')); }", jsonStr];
  [self.webView evaluateJavaScript:js completionHandler:nil];
}

- (void)_minimizeDirectStreamToHome:(AFStreamViewController *)vc {
  if (vc == nil || vc.closed) return;
  if (self.minimizedStreamVC != nil && self.minimizedStreamVC != vc) {
    AFStreamViewController *oldVc = self.minimizedStreamVC;
    self.minimizedStreamVC = nil;
    if (!oldVc.closed) { [oldVc terminateActiveStreamForAppExit]; }
  }
  self.minimizedStreamVC = vc;
  [vc prepareForMinimizeToHome];
  NSString *macId = [vc.config.macId copy];
  [self _notifyWebMinimizedToHome:macId];
  if (self.presentedViewController == vc && !vc.isBeingDismissed) {
    [self dismissViewControllerAnimated:YES completion:nil];
  }
}

- (void)_presentDirectStreamWithConfig:(AFStreamSessionConfig *)config
                             onDismiss:(AFStreamDismissBlock)onDismiss
                       onSwitchProDraw:(void (^ _Nullable)(void))onSwitchProDraw
                         onStopSession:(void (^ _Nullable)(void))onStopSession
                      displayCallbacks:(AFStreamDisplayCallbacks *)displayCallbacks
                          retryAllowed:(BOOL)retryAllowed {
  __weak AFViewController *weakSelf = self;
  void (^presentBlock)(BOOL) = ^(BOOL animatedPresent) {
    AFViewController *ss = weakSelf;
    if (ss == nil) {
      [config clearSecrets];
      if (onStopSession != nil) { onStopSession(); }
      if (onDismiss != nil) { onDismiss(AFStreamExitError, config.useChineseUI ? @"视图已释放" : @"Stream view released"); }
      return;
    }
    [ss _finishPresentDirectStream:config onDismiss:onDismiss onSwitchProDraw:onSwitchProDraw
                     onStopSession:onStopSession displayCallbacks:displayCallbacks animated:animatedPresent];
  };
  if (self.minimizedStreamVC != nil) {
    AFStreamViewController *oldMin = self.minimizedStreamVC;
    self.minimizedStreamVC = nil;
    if (!oldMin.closed) { [oldMin teardownForReplacementWithReason:AFStreamExitSwitchDevice]; }
  }
  UIViewController *cur = self.presentedViewController;
  if (cur == nil) { presentBlock(YES); return; }
  if ([cur isKindOfClass:[AFStreamViewController class]]) {
    [(AFStreamViewController *)cur teardownForReplacementWithReason:AFStreamExitSwitchDevice];
  }
  if (cur.isBeingDismissed || cur.isBeingPresented) {
    id<UIViewControllerTransitionCoordinator> coord = cur.transitionCoordinator;
    if (coord != nil) {
      [coord animateAlongsideTransition:nil completion:^(id<UIViewControllerTransitionCoordinatorContext> _Nonnull ctx) {
        (void)ctx;
        dispatch_async(dispatch_get_main_queue(), ^{
          AFViewController *ss = weakSelf;
          if (ss == nil) { presentBlock(NO); return; }
          UIViewController *rem = ss.presentedViewController;
          if (rem == nil) { presentBlock(NO); return; }
          if (!rem.isBeingDismissed && !rem.isBeingPresented) {
            if ([rem isKindOfClass:[AFStreamViewController class]]) {
              [(AFStreamViewController *)rem teardownForReplacementWithReason:AFStreamExitSwitchDevice];
            }
            [ss dismissViewControllerAnimated:NO completion:^{ presentBlock(NO); }];
          } else {
            NSString *msg = config.useChineseUI ? @"直连视图正在切换，请重试" : @"Stream view transition busy";
            [ss _abortPendingStreamConfig:config onStopSession:onStopSession onDismiss:onDismiss message:msg];
          }
        });
      }];
      return;
    }
    if (retryAllowed) {
      dispatch_async(dispatch_get_main_queue(), ^{
        AFViewController *ss = weakSelf;
        if (ss == nil) { presentBlock(NO); return; }
        [ss _presentDirectStreamWithConfig:config onDismiss:onDismiss onSwitchProDraw:onSwitchProDraw
                             onStopSession:onStopSession displayCallbacks:displayCallbacks retryAllowed:NO];
      });
      return;
    }
    NSString *msg = config.useChineseUI ? @"旧直连视图尚未关闭，请重试" : @"Previous stream view still dismissing";
    [self _abortPendingStreamConfig:config onStopSession:onStopSession onDismiss:onDismiss message:msg];
    return;
  }
  [self dismissViewControllerAnimated:NO completion:^{ presentBlock(NO); }];
}

- (void)_configureMinimizedStreamProviders {
  __weak AFViewController *weakSelf = self;
  _bridge.streamResumeProvider = ^BOOL(NSString *macId) {
    __block BOOL resumed = NO;
    void (^work)(void) = ^{
      AFViewController *ss = weakSelf;
      if (ss == nil || ss.view.window == nil || ss.presentedViewController != nil) return;
      if ([UIApplication sharedApplication].applicationState == UIApplicationStateBackground) return;
      AFStreamViewController *vc = ss.minimizedStreamVC;
      if (vc == nil) return;
      if (vc.closed || !vc.minimizedToHome) {
        ss.minimizedStreamVC = nil;
        return;
      }
      if (macId.length > 0 && ![vc.config.macId isEqualToString:macId]) return;
      ss.minimizedStreamVC = nil;
      [vc resumeFromHomePresentation];
      [ss presentViewController:vc animated:YES completion:nil];
      resumed = YES;
    };
    if ([NSThread isMainThread]) { work(); }
    else { dispatch_sync(dispatch_get_main_queue(), work); }
    return resumed;
  };
  _bridge.streamTeardownMinimizedProvider = ^NSString * _Nullable(NSString * _Nullable macId, BOOL sendStop) {
    __block NSString *closedMacId = nil;
    void (^work)(void) = ^{
      AFViewController *ss = weakSelf;
      if (ss == nil) return;
      AFStreamViewController *vc = ss.minimizedStreamVC;
      if (vc == nil) return;
      if (macId.length > 0 && ![vc.config.macId isEqualToString:macId]) return;
      ss.minimizedStreamVC = nil;
      if (vc.closed) return;
      closedMacId = [vc.config.macId copy];
      if (sendStop) {
        void (^stopCb)(void) = vc.onRequestStopSession;
        vc.onRequestStopSession = nil;
        if (stopCb != nil) { stopCb(); }
      } else {
        vc.onRequestStopSession = nil;
      }
      [vc forceCloseWithReason:AFStreamExitDisconnected message:nil];
    };
    if ([NSThread isMainThread]) { work(); }
    else { dispatch_sync(dispatch_get_main_queue(), work); }
    return closedMacId;
  };
}

- (void)_configureBridgeCallbacks {
  __weak AFViewController *weakSelf = self;
  [self _configureScreenProviders];
  [self _configureMinimizedStreamProviders];
  _bridge.streamPresentProvider = ^(AFStreamSessionConfig *config,
                                    AFStreamDismissBlock onDismiss,
                                    void (^onSwitchProDraw)(void),
                                    void (^onStopSession)(void),
                                    AFStreamDisplayCallbacks *displayCallbacks) {
    dispatch_async(dispatch_get_main_queue(), ^{
      AFViewController *strongSelf = weakSelf;
      if (strongSelf == nil) {
        [config clearSecrets];
        if (onStopSession != nil) { onStopSession(); }
        if (onDismiss != nil) { onDismiss(AFStreamExitError, config.useChineseUI ? @"视图已释放" : @"Stream view released"); }
        return;
      }
      [strongSelf _presentDirectStreamWithConfig:config onDismiss:onDismiss onSwitchProDraw:onSwitchProDraw
                                   onStopSession:onStopSession displayCallbacks:displayCallbacks retryAllowed:YES];
    });
  };
  _bridge.onDirectStreamEnded = ^(NSString *macId, AFStreamExitReason reason, NSString * _Nullable message) {
    dispatch_async(dispatch_get_main_queue(), ^{
      AFViewController *strongSelf = weakSelf;
      if (strongSelf == nil) return;
      if (strongSelf.minimizedStreamVC != nil &&
          (strongSelf.minimizedStreamVC.closed || [strongSelf.minimizedStreamVC.config.macId isEqualToString:macId])) {
        strongSelf.minimizedStreamVC = nil;
      }
      if (strongSelf.bridge.isDirectStreamActive) return;
      NSDictionary *payload = @{@"id": macId ?: @"", @"reason": @(reason), @"message": message ?: @""};
      NSData *jsonData = [NSJSONSerialization dataWithJSONObject:payload options:0 error:nil];
      NSString *jsonStr = jsonData ? [[NSString alloc] initWithData:jsonData encoding:NSUTF8StringEncoding] : @"{}";
      NSString *js = [NSString stringWithFormat:
          @"if (window.__afarDirectEnded) { window.__afarDirectEnded(%@); } "
          @"else { document.dispatchEvent(new Event('visibilitychange')); }", jsonStr];
      [strongSelf.webView evaluateJavaScript:js completionHandler:nil];
    });
  };
  __block BOOL reviewPromptPending = NO;
  _bridge.reviewPromptProvider = ^(void (^markPrompted)(void)) {
    dispatch_async(dispatch_get_main_queue(), ^{
      if (reviewPromptPending) return;
      reviewPromptPending = YES;
      dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(600 * NSEC_PER_MSEC)),
                     dispatch_get_main_queue(), ^{
                       reviewPromptPending = NO;
                       AFViewController *strongSelf = weakSelf;
                       if (strongSelf == nil || strongSelf.presentedViewController != nil) return;
                       UIWindowScene *ws = strongSelf.view.window.windowScene;
                       if (ws != nil && ws.activationState == UISceneActivationStateForegroundActive) {
                         if (markPrompted != nil) markPrompted();
                         [AFReviewPresenter requestReviewIn:ws];
                       }
                     });
    });
  };
}

- (void)viewDidLoad {
  [super viewDidLoad];
  self.view.backgroundColor = [UIColor whiteColor];

  WKWebViewConfiguration *cfg = [[WKWebViewConfiguration alloc] init];
  WKUserContentController *ucc = [[WKUserContentController alloc] init];

  NSString *shimPath = [[NSBundle mainBundle] pathForResource:@"AFShim" ofType:@"js"];
  NSString *shimSrc =
      shimPath ? [NSString stringWithContentsOfFile:shimPath encoding:NSUTF8StringEncoding error:nil]
               : nil;
  if (shimSrc.length > 0) {
    WKUserScript *script =
        [[WKUserScript alloc] initWithSource:shimSrc
                               injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                            forMainFrameOnly:YES];
    [ucc addUserScript:script];
  }

  [AFMacEntry setAutoChroma444Capable:[AFStreamDecoder supportsHardwareHevc444]];
  _bridge = [[AFBridge alloc] init];
  [_bridge recordAppLaunch];
  [self _configureBridgeCallbacks];
  [ucc addScriptMessageHandlerWithReply:_bridge
                           contentWorld:[WKContentWorld pageWorld]
                                   name:@"afarBridge"];
  cfg.userContentController = ucc;

  self.uiDir = [[NSBundle mainBundle] URLForResource:@"ui" withExtension:nil];
  if (self.uiDir != nil) {
    AFUISchemeHandler *handler = [[AFUISchemeHandler alloc] init];
    handler.uiDir = self.uiDir;
    [cfg setURLSchemeHandler:handler forURLScheme:@"afar"];
  }

  _webView = [[WKWebView alloc] initWithFrame:self.view.bounds configuration:cfg];
  _webView.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
  _webView.opaque = NO;
  _webView.backgroundColor = [UIColor whiteColor];
  _webView.scrollView.backgroundColor = [UIColor whiteColor];
  _webView.scrollView.bounces = NO;
  _webView.scrollView.contentInsetAdjustmentBehavior = UIScrollViewContentInsetAdjustmentNever;
  [self.view addSubview:_webView];

  [self _loadInitialPageIfReady];
}

- (void)viewDidLayoutSubviews {
  [super viewDidLayoutSubviews];
  if (!CGRectIsEmpty(self.view.bounds)) {
    _webView.frame = self.view.bounds;
    [self _loadInitialPageIfReady];
  }
}

- (void)_loadInitialPageIfReady {
  if (self.initialPageLoaded) return;
  if (self.view.bounds.size.width < 1.0 || self.view.bounds.size.height < 1.0) return;
  self.initialPageLoaded = YES;
  if (self.uiDir != nil) {
    [_webView loadRequest:[NSURLRequest requestWithURL:[NSURL URLWithString:@"afar://localhost/index.html"]]];
  } else {
    NSURL *indexUrl = [[NSBundle mainBundle] URLForResource:@"index" withExtension:@"html"];
    if (indexUrl != nil) {
      [_webView loadFileURL:indexUrl allowingReadAccessToURL:[indexUrl URLByDeletingLastPathComponent]];
    }
  }
}

- (void)terminateActiveStreamForAppExit {
  if ([self.presentedViewController isKindOfClass:[AFStreamViewController class]]) {
    [(AFStreamViewController *)self.presentedViewController terminateActiveStreamForAppExit];
  }
  AFStreamViewController *minVc = self.minimizedStreamVC;
  self.minimizedStreamVC = nil;
  if (minVc != nil && !minVc.closed) {
    [minVc terminateActiveStreamForAppExit];
  }
}

- (void)notifyDidEnterBackground {
  [_bridge noteAppDidEnterBackground];
}

- (void)notifyDidBecomeActive {
  if (self.presentedViewController != nil) {
    return;
  }
  [_bridge disconnectActiveSidecarOnForegroundReturn];
  [_webView evaluateJavaScript:@"document.dispatchEvent(new Event('visibilitychange'));"
             completionHandler:nil];
}

@end

@interface AFSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property (nonatomic, strong) UIWindow *window;
@property (nonatomic, strong) AFViewController *rootController;
@end

@implementation AFSceneDelegate

- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session
      options:(UISceneConnectionOptions *)connectionOptions {
  (void)session;
  (void)connectionOptions;
  if (![scene isKindOfClass:[UIWindowScene class]]) return;
  UIWindowScene *ws = (UIWindowScene *)scene;
  self.window = [[UIWindow alloc] initWithWindowScene:ws];
  self.rootController = [[AFViewController alloc] init];
  self.window.rootViewController = self.rootController;
  [self.window makeKeyAndVisible];
}

- (void)sceneDidEnterBackground:(UIScene *)scene {
  (void)scene;
  [self.rootController notifyDidEnterBackground];
}

- (void)sceneDidBecomeActive:(UIScene *)scene {
  (void)scene;
  [self.rootController notifyDidBecomeActive];
}

- (void)sceneDidDisconnect:(UIScene *)scene {
  (void)scene;
  [self.rootController terminateActiveStreamForAppExit];
}

@end

@interface AFAppDelegate : UIResponder <UIApplicationDelegate>
@end

@implementation AFAppDelegate

- (void)applicationWillTerminate:(UIApplication *)application {
  for (UIScene *sc in application.connectedScenes) {
    if ([sc.delegate isKindOfClass:[AFSceneDelegate class]]) {
      [((AFSceneDelegate *)sc.delegate).rootController terminateActiveStreamForAppExit];
    }
  }
}

- (UISceneConfiguration *)application:(UIApplication *)application
    configurationForConnectingSceneSession:(UISceneSession *)connectingSceneSession
                                   options:(UISceneConnectionOptions *)options {
  (void)application;
  (void)options;
  UISceneConfiguration *cfg =
      [[UISceneConfiguration alloc] initWithName:@"Default"
                                     sessionRole:connectingSceneSession.role];
  cfg.delegateClass = [AFSceneDelegate class];
  return cfg;
}

@end

int main(int argc, char *argv[]) {
  @autoreleasepool {
    return UIApplicationMain(argc, argv, nil, NSStringFromClass([AFAppDelegate class]));
  }
}

#endif /* TARGET_OS_IPHONE */
