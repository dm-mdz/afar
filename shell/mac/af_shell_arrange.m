/**
 ******************************************************************************
 * @file    af_shell_arrange.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   macOS 独立 540×500 屏幕排列轻窗口 NSWindow + WKWebView 实现（AF-002）。
 ******************************************************************************
 */

#include <dm/link.h>
#include <dm/module.h>
#include "af_modules.h"
#include "af_ui_ipc.h"
#include "plat/af_plat.h"
#include "af_shell_app.h"
#include "af_shell_arrange.h"
#include "af_shell_menu.h"
#include "af_shell_win.h"
#include "plat/af_objc_undef.h"

#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>

#include <stdio.h>
#include <string.h>

@interface AFArrangeWeakScriptHandler : NSObject <WKScriptMessageHandler>
@property (nonatomic, weak) id<WKScriptMessageHandler> target;
@end

@implementation AFArrangeWeakScriptHandler
- (void)userContentController:(WKUserContentController *)oUcc
      didReceiveScriptMessage:(WKScriptMessage *)oMsg
{
  [self.target userContentController:oUcc didReceiveScriptMessage:oMsg];
}
@end

@interface AFArrangeWinController : NSObject <NSWindowDelegate, WKNavigationDelegate,
                                              WKScriptMessageHandler>
@property (nonatomic, strong) NSWindow *window;
@property (nonatomic, strong) WKWebView *webView;
@property (nonatomic, copy) NSString *lastJson;
@property (nonatomic, assign) BOOL loaded;
@property (nonatomic, assign) BOOL visible;
@property (nonatomic, assign) uint64 hideGen;
- (void)showWindow;
- (void)hideWindow;
- (void)pushJson:(NSString *)oJson;
- (void)refreshLang;
- (void)teardown;
@end

static AFArrangeWinController *g_oArrangeCtrl = nil;
static char g_acArrangeHtmlOverride[512];

static void af__post_arrange_cmd(const char *pcJson)
{
  if (NULL == pcJson)
  {
    return;
  }
  (void)dm_queue_post_async(AF_LINK_DISP_LAYOUT_MSG, pcJson, (uint32)strlen(pcJson));
}

static NSString *af__find_arrange_html(void)
{
  NSFileManager *oFm = [NSFileManager defaultManager];
  if ('\0' != g_acArrangeHtmlOverride[0])
  {
    NSString *oCustom = [NSString stringWithUTF8String:g_acArrangeHtmlOverride];
    if ((nil != oCustom) && [oFm isReadableFileAtPath:oCustom])
    {
      return oCustom;
    }
  }
  NSString *oRes = [[NSBundle mainBundle] pathForResource:@"arrange" ofType:@"html"];
  if ((nil != oRes) && [oFm isReadableFileAtPath:oRes])
  {
    return oRes;
  }
  NSString *oCwd =
      [[oFm currentDirectoryPath] stringByAppendingPathComponent:@"shell/ui/arrange.html"];
  if ([oFm isReadableFileAtPath:oCwd])
  {
    return oCwd;
  }
  NSString *oExe = [[NSBundle mainBundle] executablePath];
  if (nil != oExe)
  {
    NSString *oRoot = [[[[oExe stringByDeletingLastPathComponent] stringByDeletingLastPathComponent]
        stringByDeletingLastPathComponent] stringByDeletingLastPathComponent];
    NSString *oDev = [oRoot stringByAppendingPathComponent:@"shell/ui/arrange.html"];
    if ([oFm isReadableFileAtPath:oDev])
    {
      return oDev;
    }
  }
  return nil;
}

@implementation AFArrangeWinController

- (void)ensureCreated
{
  if (nil != self.window)
  {
    return;
  }
  NSRect stRect = NSMakeRect(0.0, 0.0, 540.0, 500.0);
  NSWindowStyleMask uStyle = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                             | NSWindowStyleMaskMiniaturizable;
  self.window = [[NSWindow alloc] initWithContentRect:stRect
                                            styleMask:uStyle
                                              backing:NSBackingStoreBuffered
                                                defer:NO];
  self.window.title = (DM_TRUE == af_shell_lang_is_zh()) ? @"屏幕排列" : @"Display Arrangement";
  self.window.backgroundColor = [NSColor whiteColor];
  self.window.releasedWhenClosed = NO;
  self.window.delegate = self;
  [self.window center];

  WKWebViewConfiguration *oCfg = [[WKWebViewConfiguration alloc] init];
  WKUserContentController *oUcc = [[WKUserContentController alloc] init];
  AFArrangeWeakScriptHandler *oProxy = [[AFArrangeWeakScriptHandler alloc] init];
  oProxy.target = self;
  [oUcc addScriptMessageHandler:oProxy name:@"afarArrange"];
  oCfg.userContentController = oUcc;

  self.webView = [[WKWebView alloc] initWithFrame:stRect configuration:oCfg];
  self.webView.navigationDelegate = self;
  self.webView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  self.window.contentView = self.webView;
  self.loaded = NO;

  NSString *oPath = af__find_arrange_html();
  NSString *oHtml = nil;
  if (nil != oPath)
  {
    oHtml = [NSString stringWithContentsOfFile:oPath encoding:NSUTF8StringEncoding error:nil];
  }
  if (nil != oHtml)
  {
    NSURL *oBase = [NSURL fileURLWithPath:[oPath stringByDeletingLastPathComponent]];
    [self.webView loadHTMLString:oHtml baseURL:oBase];
  }
  else
  {
    [self.webView loadHTMLString:@"<!doctype html><html><body></body></html>" baseURL:nil];
  }
}

- (void)releaseWebView
{
  if (nil != self.webView)
  {
    [self.webView.configuration.userContentController
        removeScriptMessageHandlerForName:@"afarArrange"];
    self.webView.navigationDelegate = nil;
    af_plat_webview_force_close((__bridge void *)self.webView);
    [self.webView removeFromSuperview];
    self.webView = nil;
  }
  self.loaded = NO;
  if (nil != self.window)
  {
    self.window.delegate = nil;
    [self.window setContentView:nil];
    [self.window orderOut:nil];
    [self.window close];
    self.window = nil;
  }
}

- (void)showWindow
{
  self.hideGen++;
  [self ensureCreated];
  af_shell_policy_set_win(AF_SHELL_WIN_ARRANGE, DM_TRUE);
  [self.window makeKeyAndOrderFront:nil];
  [NSApp activateIgnoringOtherApps:YES];
  self.visible = YES;
  af__post_arrange_cmd("{\"cmd\":\"ready\"}");
  if (self.loaded)
  {
    [self evalLang];
    if (nil != self.lastJson)
    {
      [self evalPush:self.lastJson];
    }
  }
}

- (void)scheduleHiddenRelease
{
  af_shell_policy_set_win(AF_SHELL_WIN_ARRANGE, DM_FALSE);
  uint64 u64Gen = ++self.hideGen;
  __weak AFArrangeWinController *oWeak = self;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(30LL * NSEC_PER_SEC)),
                 dispatch_get_main_queue(), ^{
                   AFArrangeWinController *oStrong = oWeak;
                   if ((nil != oStrong) && (!oStrong.visible) && (oStrong.hideGen == u64Gen))
                   {
                     [oStrong releaseWebView];
                   }
                 });
}

- (void)hideWindow
{
  BOOL bWasVis = self.visible;
  self.visible = NO;
  if (nil != self.window)
  {
    [self.window orderOut:nil];
  }
  [self scheduleHiddenRelease];
  if (bWasVis)
  {
    af__post_arrange_cmd("{\"cmd\":\"close\"}");
  }
}

- (void)evalPush:(NSString *)oJson
{
  if ((nil == self.webView) || (!self.loaded) || (nil == oJson))
  {
    return;
  }
  NSString *oSafe = [oJson stringByReplacingOccurrencesOfString:@"\u2028" withString:@"\\u2028"];
  oSafe = [oSafe stringByReplacingOccurrencesOfString:@"\u2029" withString:@"\\u2029"];
  NSString *oJs =
      [NSString stringWithFormat:@"window.__afarOnLayout && window.__afarOnLayout(%@);", oSafe];
  [self.webView evaluateJavaScript:oJs completionHandler:nil];
}

- (void)pushJson:(NSString *)oJson
{
  self.lastJson = oJson;
  if (self.visible)
  {
    [self evalPush:oJson];
  }
}

- (BOOL)windowShouldClose:(NSWindow *)oSender
{
  (void)oSender;
  return YES;
}

- (void)windowWillClose:(NSNotification *)oNote
{
  (void)oNote;
  if (!self.visible)
  {
    return;
  }
  self.visible = NO;
  [self scheduleHiddenRelease];
  af__post_arrange_cmd("{\"cmd\":\"close\"}");
}

- (void)evalLang
{
  if ((nil == self.webView) || (!self.loaded))
  {
    return;
  }
  const char *pcLang = (DM_TRUE == af_shell_lang_is_zh()) ? "zh" : "en";
  NSString *oJs =
      [NSString stringWithFormat:@"window.__afarSetLang && window.__afarSetLang('%s');", pcLang];
  [self.webView evaluateJavaScript:oJs completionHandler:nil];
}

- (void)refreshLang
{
  if (nil != self.window)
  {
    self.window.title = (DM_TRUE == af_shell_lang_is_zh()) ? @"屏幕排列" : @"Display Arrangement";
  }
  [self evalLang];
}

- (void)webView:(WKWebView *)oWv didFinishNavigation:(WKNavigation *)oNav
{
  (void)oWv;
  (void)oNav;
  self.loaded = YES;
  [self evalLang];
  if (self.visible && (nil != self.lastJson))
  {
    [self evalPush:self.lastJson];
  }
}

- (BOOL)handleLangMessage:(NSString *)oBody
{
  NSData *oData = [oBody dataUsingEncoding:NSUTF8StringEncoding];
  if (nil == oData)
  {
    return NO;
  }
  id oObj = [NSJSONSerialization JSONObjectWithData:oData options:0 error:nil];
  if (![oObj isKindOfClass:[NSDictionary class]])
  {
    return NO;
  }
  NSDictionary *oDict = (NSDictionary *)oObj;
  if (![oDict[@"cmd"] isEqualToString:@"lang"])
  {
    return NO;
  }
  NSString *oLang = [oDict[@"lang"] isKindOfClass:[NSString class]] ? oDict[@"lang"] : @"";
  af_shell_lang_set([oLang UTF8String]);
  if (nil != self.window)
  {
    self.window.title = (DM_TRUE == af_shell_lang_is_zh()) ? @"屏幕排列" : @"Display Arrangement";
  }
  af_shell_menu_refresh_lang();
  af_shell_win_refresh_lang();
  return YES;
}

- (void)userContentController:(WKUserContentController *)oUcc
      didReceiveScriptMessage:(WKScriptMessage *)oMsg
{
  (void)oUcc;
  NSString *oBody = nil;
  if ([oMsg.body isKindOfClass:[NSString class]])
  {
    oBody = (NSString *)oMsg.body;
  }
  else if ([oMsg.body isKindOfClass:[NSDictionary class]])
  {
    NSData *oData = [NSJSONSerialization dataWithJSONObject:oMsg.body options:0 error:nil];
    if (nil != oData)
    {
      oBody = [[NSString alloc] initWithData:oData encoding:NSUTF8StringEncoding];
    }
  }
  if ((nil == oBody) || (0u == oBody.length))
  {
    return;
  }
  if ([self handleLangMessage:oBody])
  {
    return;
  }
  af__post_arrange_cmd([oBody UTF8String]);
}

- (void)teardown
{
  BOOL bWasVis = self.visible;
  self.hideGen++;
  self.visible = NO;
  af_shell_policy_set_win(AF_SHELL_WIN_ARRANGE, DM_FALSE);
  [self releaseWebView];
  self.lastJson = nil;
  if (bWasVis)
  {
    af__post_arrange_cmd("{\"cmd\":\"close\"}");
  }
}

@end

static void af__arr_on_main(void (^oBlock)(void))
{
  if ([NSThread isMainThread])
  {
    oBlock();
  }
  else
  {
    dispatch_async(dispatch_get_main_queue(), oBlock);
  }
}

void af_shell_arrange_set_html_path(const char *pcPath)
{
  if (NULL == pcPath)
  {
    g_acArrangeHtmlOverride[0] = '\0';
  }
  else
  {
    snprintf(g_acArrangeHtmlOverride, sizeof(g_acArrangeHtmlOverride), "%s", pcPath);
  }
}

void af_shell_arrange_show(bool_t bShow)
{
  @autoreleasepool
  {
    af__arr_on_main(^{
      if (bShow)
      {
        if (nil == g_oArrangeCtrl)
        {
          g_oArrangeCtrl = [[AFArrangeWinController alloc] init];
        }
        [g_oArrangeCtrl showWindow];
      }
      else if (nil != g_oArrangeCtrl)
      {
        [g_oArrangeCtrl hideWindow];
      }
    });
  }
}

void af_shell_arrange_push_json(const char *pcJson)
{
  if (NULL == pcJson)
  {
    return;
  }
  @autoreleasepool
  {
    NSString *oCopy = [[NSString alloc] initWithUTF8String:pcJson];
    if (nil == oCopy)
    {
      return;
    }
    dispatch_async(dispatch_get_main_queue(), ^{
      if (nil == g_oArrangeCtrl)
      {
        return;
      }
      [g_oArrangeCtrl pushJson:oCopy];
    });
  }
}

void af_shell_arrange_push(const char *pcLayoutJson)
{
  af_shell_arrange_push_json(pcLayoutJson);
}

void af_shell_arrange_teardown(void)
{
  @autoreleasepool
  {
    af__arr_on_main(^{
      if (nil != g_oArrangeCtrl)
      {
        [g_oArrangeCtrl teardown];
        g_oArrangeCtrl = nil;
      }
      else
      {
        af_shell_policy_set_win(AF_SHELL_WIN_ARRANGE, DM_FALSE);
      }
    });
  }
}

void af_shell_arrange_destroy(void)
{
  af_shell_arrange_teardown();
}

void af_shell_arrange_refresh_lang(void)
{
  @autoreleasepool
  {
    af__arr_on_main(^{
      if (nil != g_oArrangeCtrl)
      {
        [g_oArrangeCtrl refreshLang];
      }
    });
  }
}

bool_t af_shell_arrange_is_visible(void)
{
  @autoreleasepool
  {
    __block bool_t bVis = DM_FALSE;
    if ([NSThread isMainThread])
    {
      bVis = ((nil != g_oArrangeCtrl) && g_oArrangeCtrl.visible) ? DM_TRUE : DM_FALSE;
    }
    else
    {
      dispatch_sync(dispatch_get_main_queue(), ^{
        bVis = ((nil != g_oArrangeCtrl) && g_oArrangeCtrl.visible) ? DM_TRUE : DM_FALSE;
      });
    }
    return bVis;
  }
}
