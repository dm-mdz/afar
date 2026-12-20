/**
 * @file    af_vw_mac_app.m
 * @brief   macOS afar-viewer 主控台 NSWindow + WKWebView、afar://ui/ 协议、shim 注入与生命周期。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "vw_mac_app"

#include "af_vw_mac_internal.h"
#include <dm/log.h>
#include <dm/mem.h>
#include "plat/af_objc_undef.h"

#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>

#include <limits.h>
#include <mach-o/dyld.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef void (^af_vw_reply_cb)(id _Nullable oReply, NSString *_Nullable oErrMsg);
typedef void (^af_vw_chrome_cb)(NSString *oAction);

static af_vw_mac_cfg_st g_stAppCfg;
static _Atomic uint64 g_u64NextBridgeId = 1ULL;
static _Atomic uint64 g_a64WakeTickMs = 0ULL;
static _Atomic bool_t g_bAppInited = DM_FALSE;
static _Atomic bool_t g_bLoopRunning = DM_FALSE;
static _Atomic bool_t g_bQuitRequested = DM_FALSE;
static bool_t g_bConsoleOpen = DM_FALSE;
static bool_t g_bStreamOpen = DM_FALSE;
static bool_t g_bAllClosedNotified = DM_FALSE;

static uint64 af__mac_uptime_ms(void) {
  struct timespec stTs;
  return (0 == clock_gettime(CLOCK_UPTIME_RAW, &stTs))
             ? (((uint64)stTs.tv_sec * 1000ULL) + ((uint64)stTs.tv_nsec / 1000000ULL))
             : 0ULL;
}

/* ---- 路径解析与安全校验 ---- */

static NSString *af__mime_for_path(dm_in NSString *oPath) {
  NSString *oExt = [[oPath pathExtension] lowercaseString];
  if ([oExt isEqualToString:@"html"] || [oExt isEqualToString:@"htm"]) { return @"text/html; charset=utf-8"; }
  if ([oExt isEqualToString:@"js"] || [oExt isEqualToString:@"mjs"]) { return @"application/javascript; charset=utf-8"; }
  if ([oExt isEqualToString:@"css"]) { return @"text/css; charset=utf-8"; }
  if ([oExt isEqualToString:@"svg"]) { return @"image/svg+xml"; }
  if ([oExt isEqualToString:@"png"]) { return @"image/png"; }
  if ([oExt isEqualToString:@"json"]) { return @"application/json; charset=utf-8"; }
  return @"application/octet-stream";
}

bool_t af_vw_mac_resolve_ui_file(dm_in const char *pcUiDir, dm_in const char *pcRelPath,
                                 dm_out char *pcOut, dm_in size_t uCap) {
  char acBaseReal[PATH_MAX], acJoin[PATH_MAX], acTargetReal[PATH_MAX];
  const char *pcRel = NULL;
  size_t uBaseLen = 0u;

  if ((NULL == pcUiDir) || ('\0' == pcUiDir[0]) || (NULL == pcOut) || (0u == uCap)) { return DM_FALSE; }
  pcOut[0] = '\0';
  pcRel = ((NULL != pcRelPath) && ('\0' != pcRelPath[0])) ? pcRelPath : "index.html";
  while ('/' == *pcRel) { pcRel++; }
  if ('\0' == *pcRel) { pcRel = "index.html"; }
  if ((NULL != strstr(pcRel, "..")) || (NULL != strchr(pcRel, '\\'))) { return DM_FALSE; }
  if (NULL == realpath(pcUiDir, acBaseReal)) { return DM_FALSE; }
  if (snprintf(acJoin, sizeof(acJoin), "%s/%s", acBaseReal, pcRel) >= (int)sizeof(acJoin)) { return DM_FALSE; }
  if (NULL == realpath(acJoin, acTargetReal)) { return DM_FALSE; }
  uBaseLen = strlen(acBaseReal);
  if ((0 != strncmp(acTargetReal, acBaseReal, uBaseLen)) ||
      (('/' != acTargetReal[uBaseLen]) && ('\0' != acTargetReal[uBaseLen]))) { return DM_FALSE; }
  if ((strlen(acTargetReal) + 1u) > uCap) { return DM_FALSE; }
  (void)snprintf(pcOut, uCap, "%s", acTargetReal);
  return DM_TRUE;
}

/* ---- afar://ui/ 自定义 WKURLSchemeHandler ---- */

@interface AFUiSchemeHandler : NSObject <WKURLSchemeHandler>
@property(nonatomic, copy) NSString *uiDir;
@end

@implementation AFUiSchemeHandler

- (void)send404:(id<WKURLSchemeTask>)oTask url:(NSURL *)oUrl {
  NSHTTPURLResponse *oResp = [[NSHTTPURLResponse alloc] initWithURL:oUrl
                                                         statusCode:404
                                                        HTTPVersion:@"HTTP/1.1"
                                                       headerFields:@{@"Content-Type" : @"text/plain"}];
  [oTask didReceiveResponse:oResp];
  [oTask didFinish];
}

- (void)webView:(WKWebView *)oWebView startURLSchemeTask:(id<WKURLSchemeTask>)oTask {
  (void)oWebView;
  NSURL *oUrl = oTask.request.URL;
  NSString *oRel = oUrl.path ?: @"/index.html";
  char acFull[PATH_MAX];

  if (!af_vw_mac_resolve_ui_file(self.uiDir.UTF8String, oRel.UTF8String, acFull, sizeof(acFull))) {
    DM_LOG_WARN("afar://ui 404 resolve failed rel=%s uiDir=%s", oRel.UTF8String ?: "",
                self.uiDir.UTF8String ?: "");
    [self send404:oTask url:oUrl];
    return;
  }
  NSString *oFile = [NSString stringWithUTF8String:acFull];
  NSData *oData = (nil != oFile) ? [NSData dataWithContentsOfFile:oFile] : nil;
  if (nil == oData) {
    DM_LOG_WARN("afar://ui 404 read failed file=%s", acFull);
    [self send404:oTask url:oUrl];
    return;
  }
  NSDictionary *oHdrs = @{
    @"Content-Type" : af__mime_for_path(oFile),
    @"Content-Length" : [NSString stringWithFormat:@"%lu", (unsigned long)oData.length],
    @"Cache-Control" : @"no-store",
    @"Access-Control-Allow-Origin" : @"*"
  };
  NSHTTPURLResponse *oResp = [[NSHTTPURLResponse alloc] initWithURL:oUrl
                                                         statusCode:200
                                                        HTTPVersion:@"HTTP/1.1"
                                                       headerFields:oHdrs];
  [oTask didReceiveResponse:oResp];
  [oTask didReceiveData:oData];
  [oTask didFinish];
}

- (void)webView:(WKWebView *)oWebView stopURLSchemeTask:(id<WKURLSchemeTask>)oTask {
  (void)oWebView;
  (void)oTask;
}

@end

/* ---- afarBridge WKScriptMessageHandlerWithReply ---- */

@interface AFVwBridgeHandler : NSObject <WKScriptMessageHandlerWithReply>
@property(nonatomic, strong) NSMutableDictionary<NSNumber *, af_vw_reply_cb> *pendingReplies;
@property(nonatomic, copy) af_vw_chrome_cb onWinChrome;
- (void)completeReq:(uint64)u64ReqId withJson:(NSString *)oJson;
- (void)cancelAllPending;
@end

@implementation AFVwBridgeHandler

- (instancetype)init {
  self = [super init];
  if (nil != self) { _pendingReplies = [NSMutableDictionary dictionary]; }
  return self;
}

- (void)userContentController:(WKUserContentController *)oUcc
      didReceiveScriptMessage:(WKScriptMessage *)oMsg
                 replyHandler:(af_vw_reply_cb)oReplyHandler {
  (void)oUcc;
  if (![oMsg.body isKindOfClass:[NSDictionary class]]) {
    oReplyHandler(@"{\"ok\":false,\"err\":{\"code\":\"bad_request\",\"message\":\"invalid payload\"}}", nil);
    return;
  }
  NSDictionary *oDict = (NSDictionary *)oMsg.body;
  NSString *oCmd = [oDict[@"cmd"] isKindOfClass:[NSString class]] ? oDict[@"cmd"] : nil;
  if ((nil == oCmd) || (0u == oCmd.length)) {
    oReplyHandler(@"{\"ok\":false,\"err\":{\"code\":\"bad_request\",\"message\":\"missing cmd\"}}", nil);
    return;
  }
  id oArgsObj = oDict[@"args"];
  if ([oCmd isEqualToString:@"win_chrome"]) {
    NSString *oAction = nil;
    if ([oArgsObj isKindOfClass:[NSDictionary class]]) {
      NSDictionary *oArgsDict = (NSDictionary *)oArgsObj;
      if ([oArgsDict[@"action"] isKindOfClass:[NSString class]]) {
        oAction = oArgsDict[@"action"];
      } else if ([oArgsDict[@"op"] isKindOfClass:[NSString class]]) {
        oAction = oArgsDict[@"op"];
      }
    }
    if ([oAction isEqualToString:@"fullscreen_state"]) {
      bool_t bFs = af_vw_mac_gfx_is_fullscreen();
      oReplyHandler(bFs ? @"{\"ok\":true,\"data\":{\"fullscreen\":true}}"
                        : @"{\"ok\":true,\"data\":{\"fullscreen\":false}}",
                    nil);
      return;
    }
    if ([oAction isEqualToString:@"toggle_fullscreen"]) {
      bool_t bNext = g_bStreamOpen ? (af_vw_mac_gfx_is_fullscreen() ? DM_FALSE : DM_TRUE) : DM_FALSE;
      af_vw_mac_gfx_toggle_fullscreen();
      oReplyHandler(bNext ? @"{\"ok\":true,\"data\":{\"fullscreen\":true}}"
                          : @"{\"ok\":true,\"data\":{\"fullscreen\":false}}",
                    nil);
      return;
    }
    oReplyHandler(@"{\"ok\":true,\"data\":{}}", nil);
    if ((nil != oAction) && (nil != self.onWinChrome)) {
      af_vw_chrome_cb oChromeCb = self.onWinChrome;
      dispatch_async(dispatch_get_main_queue(), ^{ oChromeCb(oAction); });
    }
    return;
  }
  NSString *oArgsJson = @"{}";
  if ([oArgsObj isKindOfClass:[NSDictionary class]] || [oArgsObj isKindOfClass:[NSArray class]]) {
    NSData *oArgData = [NSJSONSerialization dataWithJSONObject:oArgsObj options:0 error:nil];
    if (nil != oArgData) {
      oArgsJson = [[NSString alloc] initWithData:oArgData encoding:NSUTF8StringEncoding] ?: @"{}";
    }
  }
  uint64 u64NativeId = atomic_fetch_add_explicit(&g_u64NextBridgeId, 1ULL, memory_order_relaxed);
  @synchronized(self.pendingReplies) { self.pendingReplies[@(u64NativeId)] = [oReplyHandler copy]; }
  if (DM_SUCCESS != af_client_invoke_async(u64NativeId, oCmd.UTF8String, oArgsJson.UTF8String)) {
    [self completeReq:u64NativeId
             withJson:@"{\"ok\":false,\"err\":{\"code\":\"internal\",\"message\":\"invoke failed\"}}"];
  }
}

- (void)completeReq:(uint64)u64ReqId withJson:(NSString *)oJson {
  af_vw_reply_cb oCb = nil;
  @synchronized(self.pendingReplies) {
    NSNumber *oKey = @(u64ReqId);
    oCb = self.pendingReplies[oKey];
    if (nil != oCb) { [self.pendingReplies removeObjectForKey:oKey]; }
  }
  if (nil == oCb) { return; }
  NSString *oPayload = (nil != oJson) ? [oJson copy] : @"{\"ok\":false}";
  dispatch_async(dispatch_get_main_queue(), ^{ oCb(oPayload, nil); });
}

- (void)cancelAllPending {
  NSArray<af_vw_reply_cb> *oCbs = nil;
  @synchronized(self.pendingReplies) {
    oCbs = [self.pendingReplies allValues];
    [self.pendingReplies removeAllObjects];
  }
  for (af_vw_reply_cb oCb in oCbs) {
    oCb(@"{\"ok\":false,\"err\":{\"code\":\"canceled\",\"message\":\"closing\"}}", nil);
  }
}

@end

/* ---- 主控台窗口与全局应用委托 ---- */

@interface AFVwAppController : NSObject <NSApplicationDelegate, NSWindowDelegate, WKNavigationDelegate>
@property(nonatomic, strong) NSWindow *consoleWin;
@property(nonatomic, strong) WKWebView *consoleWebView;
@property(nonatomic, assign) BOOL consoleLoaded;
@property(nonatomic, assign) BOOL uiReady;
@property(nonatomic, assign) BOOL coldShowPending;
@property(nonatomic, assign) uint64 openStartMs;
@property(nonatomic, assign) uint64 wvReadyMs;
@property(nonatomic, assign) uint32 webContentCrashRetries;
@property(nonatomic, strong) NSMutableArray<NSString *> *pendingConsoleJs;
@property(nonatomic, weak) WKWebView *hudWebView;
@property(nonatomic, assign) BOOL hudLoaded;
@property(nonatomic, strong) NSMutableArray<NSString *> *pendingHudJs;
@property(nonatomic, strong) AFUiSchemeHandler *schemeHandler;
@property(nonatomic, strong) AFVwBridgeHandler *bridgeHandler;
@property(nonatomic, copy) NSString *shimJsText;
- (void)showConsoleWindow;
- (void)handleWinChromeAction:(NSString *)oAction;
- (void)evalJs:(NSString *)oJs onTarget:(NSString *)oTarget;
- (void)registerHud:(WKWebView *)oWv loaded:(BOOL)bLoaded;
- (void)checkAllWindowsClosed;
- (void)teardown;
@end

static AFVwAppController *g_oAppCtrl = nil;

static void af__on_main(void (^oBlk)(void)) {
  if ([NSThread isMainThread]) { oBlk(); }
  else { dispatch_async(dispatch_get_main_queue(), oBlk); }
}

@implementation AFVwAppController

- (instancetype)init {
  self = [super init];
  if (nil != self) {
    _pendingConsoleJs = [NSMutableArray array];
    _pendingHudJs = [NSMutableArray array];
    _schemeHandler = [[AFUiSchemeHandler alloc] init];
    _schemeHandler.uiDir = [NSString stringWithUTF8String:g_stAppCfg.acUiDir] ?: @"ui";
    _bridgeHandler = [[AFVwBridgeHandler alloc] init];
    __weak AFVwAppController *oWeakSelf = self;
    _bridgeHandler.onWinChrome = ^(NSString *oAction) {
      AFVwAppController *oStrong = oWeakSelf;
      if (nil != oStrong) { [oStrong handleWinChromeAction:oAction]; }
    };
    DM_LOG_INFO("mac viewer controller init uiDir=%s dataDir=%s", g_stAppCfg.acUiDir,
                g_stAppCfg.acDataDir);
    char acShimPath[PATH_MAX];
    if (af_vw_mac_resolve_ui_file(g_stAppCfg.acUiDir, "shim_desktop.js", acShimPath, sizeof(acShimPath))) {
      NSString *oP = [NSString stringWithUTF8String:acShimPath];
      _shimJsText = [NSString stringWithContentsOfFile:oP encoding:NSUTF8StringEncoding error:nil];
    }
    if ((nil == _shimJsText) || (0u == _shimJsText.length)) {
      DM_LOG_WARN("mac viewer shim_desktop.js missing or empty uiDir=%s", g_stAppCfg.acUiDir);
    }
  }
  return self;
}

- (void)configureWebViewConfig:(WKWebViewConfiguration *)oCfg {
  WKUserContentController *oUcc = [[WKUserContentController alloc] init];
  if ((nil != self.shimJsText) && (self.shimJsText.length > 0u)) {
    WKUserScript *oScript = [[WKUserScript alloc] initWithSource:self.shimJsText
                                                   injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                                                forMainFrameOnly:YES];
    [oUcc addUserScript:oScript];
  }
  [oUcc addScriptMessageHandlerWithReply:self.bridgeHandler
                            contentWorld:[WKContentWorld pageWorld]
                                    name:@"afarBridge"];
  oCfg.userContentController = oUcc;
  [oCfg setURLSchemeHandler:self.schemeHandler forURLScheme:@"afar"];
}

- (void)ensureConsoleWindow {
  if (nil != self.consoleWin) { return; }
  NSRect stRect = NSMakeRect(0.0, 0.0, 760.0, 560.0);
  NSWindowStyleMask uMask = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                            NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable |
                            NSWindowStyleMaskFullSizeContentView;
  self.consoleWin = [[NSWindow alloc] initWithContentRect:stRect
                                                styleMask:uMask
                                                  backing:NSBackingStoreBuffered
                                                    defer:NO];
  self.consoleWin.title = @"Afar";
  self.consoleWin.titlebarAppearsTransparent = YES;
  self.consoleWin.titleVisibility = NSWindowTitleHidden;
  self.consoleWin.movableByWindowBackground = YES;
  self.consoleWin.appearance = [NSAppearance appearanceNamed:NSAppearanceNameAqua];
  self.consoleWin.minSize = NSMakeSize(640.0, 480.0);
  self.consoleWin.backgroundColor = [NSColor whiteColor];
  self.consoleWin.releasedWhenClosed = NO;
  self.consoleWin.delegate = self;
  [self.consoleWin center];

  WKWebViewConfiguration *oCfg = [[WKWebViewConfiguration alloc] init];
  [self configureWebViewConfig:oCfg];
  NSRect stBounds = (nil != self.consoleWin.contentView) ? self.consoleWin.contentView.bounds : stRect;
  self.consoleWebView = [[WKWebView alloc] initWithFrame:stBounds configuration:oCfg];
  [self.consoleWebView setValue:@NO forKey:@"drawsBackground"];
  if (@available(macOS 12.0, *)) {
    self.consoleWebView.underPageBackgroundColor = [NSColor whiteColor];
  }
  self.consoleWebView.navigationDelegate = self;
  self.consoleWebView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  self.consoleWin.contentView = self.consoleWebView;
  self.consoleLoaded = NO;
  self.webContentCrashRetries = 0u;
  NSURL *oUrl = [NSURL URLWithString:@"afar://ui/index.html"];
  if (nil != oUrl) { [self.consoleWebView loadRequest:[NSURLRequest requestWithURL:oUrl]]; }
}

- (void)handleWinChromeAction:(NSString *)oAction {
  if ((nil == oAction) || (nil == self.consoleWin)) { return; }
  if ([oAction isEqualToString:@"minimize"]) {
    [self.consoleWin miniaturize:nil];
  } else if ([oAction isEqualToString:@"toggle_maximize"] || [oAction isEqualToString:@"maximize"]) {
    [self.consoleWin zoom:nil];
  } else if ([oAction isEqualToString:@"close"]) {
    [self.consoleWin performClose:nil];
  } else if ([oAction isEqualToString:@"ui_ready"]) {
    if (self.coldShowPending) { [self revealConsole:NO]; }
  }
}

- (void)revealConsole:(BOOL)bWarm {
  if (nil == self.consoleWin) { return; }
  uint64 u64Wake = atomic_exchange_explicit(&g_a64WakeTickMs, 0ULL, memory_order_acq_rel);
  uint64 u64Now = af__mac_uptime_ms();
  uint64 u64Ipc = ((0ULL != u64Wake) && (u64Now >= u64Wake)) ? (u64Now - u64Wake) : 0ULL;
  uint64 u64Wv = ((!bWarm) && (self.wvReadyMs > self.openStartMs)) ? (self.wvReadyMs - self.openStartMs) : 0ULL;
  self.coldShowPending = NO; self.uiReady = YES;
  [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
  if (self.consoleWin.isMiniaturized) { [self.consoleWin deminiaturize:nil]; }
  [self.consoleWin makeKeyAndOrderFront:nil];
  [self.consoleWin orderFrontRegardless];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  [NSApp activateIgnoringOtherApps:YES];
#pragma clang diagnostic pop
  if (bWarm && (nil != self.consoleWebView)) {
    [self.consoleWebView evaluateJavaScript:@"window.__afarConsoleVis&&window.__afarConsoleVis(true);" completionHandler:nil];
  }
  u64Now = af__mac_uptime_ms();
  DM_LOG_INFO("[vw_mac_app] console_open %s ipc_ms=%llu wv2_ms=%llu show_ms=%llu",
              bWarm ? "warm" : "cold", (unsigned long long)u64Ipc, (unsigned long long)u64Wv,
              (unsigned long long)((u64Now > self.openStartMs) ? (u64Now - self.openStartMs) : 0ULL));
}

- (void)showConsoleWindow {
  BOOL bCold = (nil == self.consoleWin);
  self.openStartMs = af__mac_uptime_ms();
  [self ensureConsoleWindow];
  g_bConsoleOpen = DM_TRUE; g_bAllClosedNotified = DM_FALSE;
  if (!bCold) {
    if (self.uiReady || (!self.coldShowPending)) { [self revealConsole:YES]; }
    return;
  }
  self.coldShowPending = YES; self.uiReady = NO; self.wvReadyMs = 0ULL;
  __weak AFVwAppController *oWeakSelf = self;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(800LL * NSEC_PER_MSEC)),
                 dispatch_get_main_queue(), ^{
    AFVwAppController *oStrong = oWeakSelf;
    if ((nil != oStrong) && oStrong.coldShowPending && (!atomic_load(&g_bQuitRequested))) {
      [oStrong revealConsole:NO];
    }
  });
}

- (void)webView:(WKWebView *)oWv didFinishNavigation:(WKNavigation *)oNav {
  (void)oNav;
  if (oWv != self.consoleWebView) { return; }
  self.consoleLoaded = YES; self.wvReadyMs = af__mac_uptime_ms(); self.webContentCrashRetries = 0u;
  DM_LOG_INFO("console webView didFinishNavigation url=%s", oWv.URL.absoluteString.UTF8String ?: "");
  NSArray<NSString *> *oQ = [self.pendingConsoleJs copy];
  [self.pendingConsoleJs removeAllObjects];
  for (NSString *oJs in oQ) { [self.consoleWebView evaluateJavaScript:oJs completionHandler:nil]; }
}

- (void)webView:(WKWebView *)oWv didFailNavigation:(WKNavigation *)oNav withError:(NSError *)oErr {
  (void)oNav;
  if (oWv != self.consoleWebView) { return; }
  DM_LOG_WARN("console webView didFailNavigation dom=%s code=%ld msg=%s",
              oErr.domain.UTF8String ?: "", (long)oErr.code, oErr.localizedDescription.UTF8String ?: "");
}

- (void)webView:(WKWebView *)oWv didFailProvisionalNavigation:(WKNavigation *)oNav withError:(NSError *)oErr {
  (void)oNav;
  if (oWv != self.consoleWebView) { return; }
  DM_LOG_WARN("console webView didFailProvisionalNavigation dom=%s code=%ld msg=%s",
              oErr.domain.UTF8String ?: "", (long)oErr.code, oErr.localizedDescription.UTF8String ?: "");
}

- (void)webViewWebContentProcessDidTerminate:(WKWebView *)oWv {
  if (oWv != self.consoleWebView) { return; }
  self.consoleLoaded = NO;
  if ((!g_bConsoleOpen) || atomic_load(&g_bQuitRequested)) { return; }
  if (self.webContentCrashRetries >= 3u) {
    DM_LOG_WARN("console webView WebContent terminated; max retries (3) reached"); return;
  }
  self.webContentCrashRetries++;
  DM_LOG_WARN("console webView WebContent terminated; reloading in 500ms (%u/3)", (unsigned)self.webContentCrashRetries);
  __weak AFVwAppController *oWeakSelf = self;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(500LL * NSEC_PER_MSEC)), dispatch_get_main_queue(), ^{
    AFVwAppController *oStrong = oWeakSelf;
    NSURL *oUrl = [NSURL URLWithString:@"afar://ui/index.html"];
    if ((nil != oStrong) && g_bConsoleOpen && (!atomic_load(&g_bQuitRequested)) &&
        (nil != oStrong.consoleWebView) && (nil != oUrl)) {
      [oStrong.consoleWebView loadRequest:[NSURLRequest requestWithURL:oUrl]];
    }
  });
}

- (void)registerHud:(WKWebView *)oWv loaded:(BOOL)bLoaded {
  self.hudWebView = oWv;
  self.hudLoaded = bLoaded;
  if (nil == oWv) { [self.pendingHudJs removeAllObjects]; return; }
  if (bLoaded && (self.pendingHudJs.count > 0u)) {
    NSArray<NSString *> *oQ = [self.pendingHudJs copy];
    [self.pendingHudJs removeAllObjects];
    for (NSString *oJs in oQ) { [oWv evaluateJavaScript:oJs completionHandler:nil]; }
  }
}

- (void)evalJs:(NSString *)oJs onTarget:(NSString *)oTarget {
  if ((nil == oJs) || (0u == oJs.length)) { return; }
  if ((nil != oTarget) && [oTarget isEqualToString:@"hud"]) {
    if ((nil != self.hudWebView) && self.hudLoaded) {
      [self.hudWebView evaluateJavaScript:oJs completionHandler:nil];
    } else if (self.pendingHudJs.count < 32u) { [self.pendingHudJs addObject:oJs]; }
    return;
  }
  if ((nil != self.consoleWebView) && self.consoleLoaded) {
    [self.consoleWebView evaluateJavaScript:oJs completionHandler:nil];
  } else if (self.pendingConsoleJs.count < 32u) { [self.pendingConsoleJs addObject:oJs]; }
}

- (void)checkAllWindowsClosed {
  if ((!g_bConsoleOpen) && (!g_bStreamOpen) && (!g_bAllClosedNotified)) {
    g_bAllClosedNotified = DM_TRUE;
    if (NULL != g_stAppCfg.pfOnAllWindowsClosed) { g_stAppCfg.pfOnAllWindowsClosed(); }
  }
}

- (BOOL)windowShouldClose:(NSWindow *)oSender {
  if ((oSender == self.consoleWin) && (!atomic_load(&g_bQuitRequested))) {
    self.coldShowPending = NO;
    [oSender orderOut:nil];
    if (nil != self.consoleWebView) {
      [self.consoleWebView evaluateJavaScript:@"window.__afarConsoleVis&&window.__afarConsoleVis(false);" completionHandler:nil];
    }
    if (!g_bStreamOpen) { [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory]; }
    return NO;
  }
  return YES;
}

- (void)windowWillClose:(NSNotification *)oNote {
  if (oNote.object != self.consoleWin) { return; }
  g_bConsoleOpen = DM_FALSE; [self checkAllWindowsClosed];
}
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)oApp { (void)oApp; return NO; }
- (BOOL)applicationShouldHandleReopen:(NSApplication *)oApp hasVisibleWindows:(BOOL)bFlag {
  (void)oApp;
  if (!bFlag) { [self showConsoleWindow]; }
  return YES;
}
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)oApp {
  (void)oApp;
  if (atomic_load(&g_bQuitRequested)) { return NSTerminateNow; }
  g_bConsoleOpen = DM_FALSE; g_bStreamOpen = DM_FALSE; [self checkAllWindowsClosed];
  return NSTerminateCancel;
}

- (void)teardown {
  self.bridgeHandler.onWinChrome = nil;
  [self.bridgeHandler cancelAllPending];
  if (nil != self.consoleWebView) {
    [self.consoleWebView.configuration.userContentController removeScriptMessageHandlerForName:@"afarBridge"];
    self.consoleWebView.navigationDelegate = nil;
    [self.consoleWebView stopLoading];
    [self.consoleWebView removeFromSuperview];
    self.consoleWebView = nil;
  }
  if (nil != self.consoleWin) {
    self.consoleWin.delegate = nil;
    [self.consoleWin setContentView:nil];
    [self.consoleWin orderOut:nil];
    [self.consoleWin close];
    self.consoleWin = nil;
  }
  self.consoleLoaded = NO;
  self.webContentCrashRetries = 0u;
  self.hudWebView = nil;
  self.hudLoaded = NO;
  [self.pendingConsoleJs removeAllObjects];
  [self.pendingHudJs removeAllObjects];
}

@end

static NSString *af__find_app_icon_path(void) {
  NSString *oIconPath = [[NSBundle mainBundle] pathForResource:@"AppIcon" ofType:@"icns"];
  char acExe[PATH_MAX];
  uint32_t u32Sz = (uint32_t)sizeof(acExe);
  NSString *oExeDir = nil;
  if (nil != oIconPath) { return oIconPath; }
  if (0 != _NSGetExecutablePath(acExe, &u32Sz)) { return nil; }
  oExeDir = [[NSString stringWithUTF8String:acExe] stringByDeletingLastPathComponent];
  if (nil == oExeDir) { return nil; }
  for (NSString *oRel in @[ @"../Resources/AppIcon.icns", @"../../shell/AppIcon.icns", @"../../../shell/AppIcon.icns" ]) {
    NSString *oCand = [[oExeDir stringByAppendingPathComponent:oRel] stringByStandardizingPath];
    if ((nil != oCand) && (0 == access(oCand.UTF8String, R_OK))) { return oCand; }
  }
  return nil;
}

static void af__apply_app_icon(void) {
  NSString *oIconPath = af__find_app_icon_path();
  NSImage *oImg = (nil != oIconPath) ? [[NSImage alloc] initWithContentsOfFile:oIconPath] : nil;
  if ((nil != oImg) && oImg.isValid) { [NSApp setApplicationIconImage:oImg]; }
}

static void af__setup_main_menu(void) {
  NSMenu *oMain = [[NSMenu alloc] init];
  NSMenuItem *oAppItem = [[NSMenuItem alloc] init];
  NSMenu *oAppMenu = [[NSMenu alloc] initWithTitle:@"Afar"];
  [oAppMenu addItemWithTitle:@"Quit Afar" action:@selector(terminate:) keyEquivalent:@"q"];
  oAppItem.submenu = oAppMenu;
  [oMain addItem:oAppItem];

  NSMenuItem *oEditItem = [[NSMenuItem alloc] init];
  NSMenu *oEdit = [[NSMenu alloc] initWithTitle:@"Edit"];
  [oEdit addItemWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@"x"];
  [oEdit addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"];
  [oEdit addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
  [oEdit addItemWithTitle:@"Select All" action:@selector(selectAll:) keyEquivalent:@"a"];
  oEditItem.submenu = oEdit;
  [oMain addItem:oEditItem];
  [NSApp setMainMenu:oMain];
}

/* ---- 内部跨模块胶水 ---- */

const af_vw_mac_cfg_st *af_vw_mac_get_cfg(void) { return &g_stAppCfg; }

void af_vw_mac_configure_webview_cfg(dm_io void *pvWkCfg) {
  if ((NULL == pvWkCfg) || (nil == g_oAppCtrl)) { return; }
  [g_oAppCtrl configureWebViewConfig:(__bridge WKWebViewConfiguration *)pvWkCfg];
}

void af_vw_mac_register_hud_webview(dm_in void *pvWebView, dm_in bool_t bLoaded) {
  WKWebView *oWv = (NULL != pvWebView) ? (__bridge WKWebView *)pvWebView : nil;
  af__on_main(^{ if (nil != g_oAppCtrl) { [g_oAppCtrl registerHud:oWv loaded:(DM_TRUE == bLoaded)]; } });
}

void af_vw_mac_set_stream_open(dm_in bool_t bOpen) {
  af__on_main(^{
    g_bStreamOpen = bOpen;
    if ((!bOpen) && (nil != g_oAppCtrl)) { [g_oAppCtrl checkAllWindowsClosed]; }
  });
}

void af_vw_mac_ui_eval_js(dm_in const char *pcTarget, dm_in const char *pcJs) {
  if (NULL == pcJs) { return; }
  @autoreleasepool {
    NSString *oTgt = (NULL != pcTarget) ? ([NSString stringWithUTF8String:pcTarget] ?: @"console") : @"console";
    NSString *oJs = [NSString stringWithUTF8String:pcJs];
    if (nil == oJs) { return; }
    af__on_main(^{ if (nil != g_oAppCtrl) { [g_oAppCtrl evalJs:oJs onTarget:oTgt]; } });
  }
}

void af_vw_mac_cmd_reply(dm_in uint64 u64ReqId, dm_in const char *pcJson) {
  @autoreleasepool {
    NSString *oJson = (NULL != pcJson) ? [NSString stringWithUTF8String:pcJson] : nil;
    if (nil != g_oAppCtrl) { [g_oAppCtrl.bridgeHandler completeReq:u64ReqId withJson:oJson]; }
  }
}

/* ---- 公共平台契约实现（af_viewer_plat.h） ---- */

int af_vw_plat_init(dm_in const af_vw_app_cfg_st *pstCfg, dm_out af_cli_plat_ops_st *pstOpsOut) {
  if ((NULL == pstCfg) || (NULL == pstOpsOut)) { return DM_INVALID; }
  memset(&g_stAppCfg, 0, sizeof(g_stAppCfg));
  memset(pstOpsOut, 0, sizeof(*pstOpsOut));
  if (NULL != pstCfg->pcUiDir) { (void)snprintf(g_stAppCfg.acUiDir, sizeof(g_stAppCfg.acUiDir), "%s", pstCfg->pcUiDir); }
  if (NULL != pstCfg->pcDataDir) { (void)snprintf(g_stAppCfg.acDataDir, sizeof(g_stAppCfg.acDataDir), "%s", pstCfg->pcDataDir); }
  if (NULL != pstCfg->pcDeviceName) { (void)snprintf(g_stAppCfg.acDeviceName, sizeof(g_stAppCfg.acDeviceName), "%s", pstCfg->pcDeviceName); }
  DM_LOG_INFO("mac viewer plat_init uiDir=%s dataDir=%s", g_stAppCfg.acUiDir, g_stAppCfg.acDataDir);
  g_stAppCfg.pfOnAllWindowsClosed = pstCfg->pfOnAllWindowsClosed;
  g_bConsoleOpen = DM_FALSE; g_bStreamOpen = DM_FALSE; g_bAllClosedNotified = DM_FALSE;
  atomic_store(&g_bQuitRequested, DM_FALSE);

  pstOpsOut->pfSecretSet = af_vw_mac_secret_set; pstOpsOut->pfSecretGet = af_vw_mac_secret_get;
  pstOpsOut->pfSecretDel = af_vw_mac_secret_del; pstOpsOut->pfMdnsBrowse = af_vw_mac_mdns_browse;
  pstOpsOut->pfProbeCaps = af_vw_mac_probe_caps; pstOpsOut->pfBiometricAuth = af_vw_mac_biometric_auth;
  pstOpsOut->pfStreamOpen = af_vw_mac_stream_open; pstOpsOut->pfStreamClose = af_vw_mac_stream_close;
  pstOpsOut->pfVideoSubmit = af_vw_mac_video_submit; pstOpsOut->pfAudioPlay = af_vw_mac_audio_play;
  pstOpsOut->pfAudioMicCtrl = af_vw_mac_audio_mic_ctrl; pstOpsOut->pfSetHudHitRects = af_vw_plat_set_hud_hit_rects;
  pstOpsOut->pfSetHotkeyInhibit = af_vw_plat_set_hotkey_inhibit; pstOpsOut->pfUiEvalJs = af_vw_mac_ui_eval_js;
  pstOpsOut->pfCmdReply = af_vw_mac_cmd_reply; pstOpsOut->pfRequestPasteLocal = af_vw_mac_input_request_paste_local;
  af_vw_mac_input_init(); af_vw_mac_media_init();
  atomic_store(&g_bAppInited, DM_TRUE);
  return DM_SUCCESS;
}

int af_vw_plat_run_loop(void) {
  @autoreleasepool {
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    af__apply_app_icon();
    if (nil == g_oAppCtrl) { g_oAppCtrl = [[AFVwAppController alloc] init]; }
    [NSApp setDelegate:g_oAppCtrl];
    af__setup_main_menu();
    atomic_store(&g_bLoopRunning, DM_TRUE);
    if (!atomic_load(&g_bQuitRequested)) { [NSApp run]; }
    atomic_store(&g_bLoopRunning, DM_FALSE);
  }
  return DM_SUCCESS;
}

void af_vw_plat_quit(void) {
  atomic_store(&g_bQuitRequested, DM_TRUE);
  @autoreleasepool {
    af__on_main(^{
      af_vw_mac_gfx_fini();
      if (nil != g_oAppCtrl) { [g_oAppCtrl teardown]; }
      if (atomic_load(&g_bLoopRunning) && (nil != NSApp)) { [NSApp terminate:nil]; }
    });
  }
}

void af_vw_plat_note_wake_tick(dm_in uint64 u64TickMs) {
  atomic_store_explicit(&g_a64WakeTickMs, u64TickMs, memory_order_release);
}

void af_vw_plat_request_quit(void) { af_vw_plat_quit(); }

void af_vw_plat_fini(void) {
  if (!atomic_exchange(&g_bAppInited, DM_FALSE)) { return; }
  af_vw_mac_input_fini();
  af_vw_mac_media_fini();
  af_vw_mac_gfx_fini();
  @autoreleasepool {
    if ([NSThread isMainThread] && (nil != g_oAppCtrl)) {
      [g_oAppCtrl teardown];
      g_oAppCtrl = nil;
    }
  }
}

void af_vw_plat_show_console(void) {
  @autoreleasepool {
    af__on_main(^{
      if (nil == g_oAppCtrl) { g_oAppCtrl = [[AFVwAppController alloc] init]; }
      [g_oAppCtrl showConsoleWindow];
    });
  }
}

void af_vw_plat_probe_codec(dm_out af_vw_codec_probe_st *pstOut) {
  bool_t b420 = DM_FALSE, b444 = DM_FALSE;
  if (NULL == pstOut) { return; }
  memset(pstOut, 0, sizeof(*pstOut));
  (void)snprintf(pstOut->acBackend, sizeof(pstOut->acBackend), "videotoolbox");
  (void)snprintf(pstOut->acDisplay, sizeof(pstOut->acDisplay), "metal_layer");
  af_vw_mac_gfx_probe_hevc(&b420, &b444);
  pstOut->bHevc420 = b420; pstOut->bHevc444 = b444; pstOut->bWebViewReady = DM_TRUE;
  @autoreleasepool {
    NSBundle *oWk = [NSBundle bundleForClass:[WKWebView class]];
    NSString *oVer = [oWk objectForInfoDictionaryKey:@"CFBundleShortVersionString"];
    (void)snprintf(pstOut->acWebViewVer, sizeof(pstOut->acWebViewVer), "WKWebView/%s",
                   (nil != oVer) ? oVer.UTF8String : "macOS");
  }
}

static bool_t af__has_ui_index(dm_in const char *pcDir) {
  char acIdx[PATH_MAX];
  if ((NULL == pcDir) || ('\0' == pcDir[0])) { return DM_FALSE; }
  if (snprintf(acIdx, sizeof(acIdx), "%s/index.html", pcDir) >= (int)sizeof(acIdx)) { return DM_FALSE; }
  return (0 == access(acIdx, R_OK)) ? DM_TRUE : DM_FALSE;
}

static void af__find_ui_dir(dm_out char *pcUiDir, dm_in size_t uUiCap) {
  char acExe[PATH_MAX], acCand[PATH_MAX];
  uint32_t u32Sz = (uint32_t)sizeof(acExe);
  NSString *oRes = [[NSBundle mainBundle] resourcePath];
  if (nil != oRes) {
    (void)snprintf(acCand, sizeof(acCand), "%s/ui", oRes.UTF8String);
    if (af__has_ui_index(acCand)) { (void)snprintf(pcUiDir, uUiCap, "%s", acCand); return; }
  }
  if (0 == _NSGetExecutablePath(acExe, &u32Sz)) {
    NSString *oExeDir = [[NSString stringWithUTF8String:acExe] stringByDeletingLastPathComponent];
    for (NSString *oRel in @[ @"../Resources/ui", @"../../ui", @"../../../ui" ]) {
      NSString *oFull = [[oExeDir stringByAppendingPathComponent:oRel] stringByStandardizingPath];
      if ((nil != oFull) && af__has_ui_index(oFull.UTF8String)) {
        (void)snprintf(pcUiDir, uUiCap, "%s", oFull.UTF8String);
        return;
      }
    }
  }
  (void)snprintf(pcUiDir, uUiCap, "ui");
}

int af_vw_plat_default_paths(dm_out char *pcDataDir, dm_in size_t uDataCap,
                             dm_out char *pcUiDir, dm_in size_t uUiCap) {
  const char *pcEnvData = getenv("AFAR_DATA_DIR");
  const char *pcEnvUi = getenv("AFAR_UI_DIR");
  const char *pcHome = getenv("HOME");
  if ((NULL != pcDataDir) && (uDataCap > 0u)) {
    if ((NULL != pcEnvData) && ('\0' != pcEnvData[0])) {
      (void)snprintf(pcDataDir, uDataCap, "%s", pcEnvData);
    } else {
      if ((NULL == pcHome) || ('\0' == pcHome[0])) { pcHome = "/tmp"; }
      (void)snprintf(pcDataDir, uDataCap, "%s/Library/Application Support/Afar", pcHome);
    }
  }
  if ((NULL != pcUiDir) && (uUiCap > 0u)) {
    if ((NULL != pcEnvUi) && ('\0' != pcEnvUi[0])) {
      (void)snprintf(pcUiDir, uUiCap, "%s", pcEnvUi);
    } else {
      @autoreleasepool { af__find_ui_dir(pcUiDir, uUiCap); }
    }
  }
  return DM_SUCCESS;
}

int af_vw_plat_hostname(dm_out char *pcOut, dm_in size_t uCap) {
  char acHost[256];
  char *pcDot = NULL;
  if ((NULL == pcOut) || (0u == uCap)) { return DM_INVALID; }
  memset(acHost, 0, sizeof(acHost));
  if ((0 == gethostname(acHost, sizeof(acHost) - 1u)) && ('\0' != acHost[0])) {
    pcDot = strstr(acHost, ".local");
    if ((NULL != pcDot) && ('\0' == pcDot[6])) { *pcDot = '\0'; }
    (void)snprintf(pcOut, uCap, "%s", acHost);
    return DM_SUCCESS;
  }
  (void)snprintf(pcOut, uCap, "Mac");
  return DM_SUCCESS;
}
