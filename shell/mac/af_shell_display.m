/**
 *******************************************************************************
 * @file    af_shell_display.m
 * @brief   原生实体屏菜单，按实际渲染尺寸区分 HiDPI 档位。
 *******************************************************************************
 */

#include <dm/link.h>
#include <dm/module.h>
#include "af_modules.h"
#include "af_shell_menu.h"
#include "plat/af_plat.h"
#include "plat/af_objc_undef.h"

#import <Cocoa/Cocoa.h>

#define AF_UI_MODE_CAP 256u

static BOOL g_bInstallingMode;

static NSString *af__tr(NSString *oZh, NSString *oEn)
{
  return af_shell_lang_is_zh() ? oZh : oEn;
}

static BOOL af__is_hidpi(const af_disp_mode_st *pstM)
{
  return (pstM->u32W > 0u) && (pstM->u32H > 0u)
         && (pstM->u32Pw > pstM->u32W) && (pstM->u32Ph > pstM->u32H);
}

static BOOL af__same_mode(const af_disp_mode_st *pstA, const af_disp_mode_st *pstB)
{
  return (pstA->u32W == pstB->u32W) && (pstA->u32H == pstB->u32H)
         && (pstA->u32Pw == pstB->u32Pw) && (pstA->u32Ph == pstB->u32Ph)
         && (pstA->u32Hz100 == pstB->u32Hz100);
}

static NSString *af__mode_title(const af_disp_mode_st *pstM)
{
  NSString *oKind = af__is_hidpi(pstM) ? @"HiDPI" : af__tr(@"普通", @"Standard");
  NSString *oSize = [NSString stringWithFormat:@"%u × %u · %@",
                     (unsigned)pstM->u32W, (unsigned)pstM->u32H, oKind];
  if (0u == pstM->u32Hz100)
  {
    return oSize;
  }
  return [oSize stringByAppendingFormat:@" · %g Hz", pstM->u32Hz100 / 100.0];
}

static NSAlert *af__display_alert(NSString *oTitle, NSString *oDetails)
{
  NSAlert *oAlert = [[NSAlert alloc] init];
  oAlert.messageText = oTitle;
  oAlert.informativeText = oDetails;
  [NSApp activateIgnoringOtherApps:YES];
  return oAlert;
}

static void af__mode_reply(int iStatus)
{
  if (DM_SUCCESS == iStatus)
  {
    return;
  }
  dispatch_async(dispatch_get_main_queue(), ^{
    NSAlert *oAlert = af__display_alert(af__tr(@"未能切换显示模式", @"Could Not Switch Display Mode"),
        af__tr(@"请重新打开显示器菜单，确认显示器在线且该档位可用。",
               @"Reopen the Displays menu and check that the display and mode are still available."));
    [oAlert runModal];
  });
}

static void af__add_reply(int iStatus)
{
  dispatch_async(dispatch_get_main_queue(), ^{
    g_bInstallingMode = NO;
    if (DM_CANCELED == iStatus)
    {
      return;
    }
    NSAlert *oAlert;
    if ((DM_SUCCESS == iStatus) || (DM_EXISTS == iStatus))
    {
      NSString *oTitle = (DM_SUCCESS == iStatus)
          ? af__tr(@"已保存 HiDPI 尺寸", @"HiDPI Size Saved")
          : af__tr(@"配置里已有这个 HiDPI 尺寸", @"HiDPI Size Already Configured");
      oAlert = af__display_alert(oTitle,
          af__tr(@"重连显示器或重启 Mac 后，在 Afar 菜单中选带 HiDPI 标记的档位。档位出现后即可切换。",
                 @"Reconnect the display or restart your Mac, then select the mode marked HiDPI in Afar when it appears."));
    }
    else
    {
      NSString *oDetails = (DM_AGAIN == iStatus)
          ? af__tr(@"显示器配置刚被修改，请重试。", @"The display configuration changed. Try again.")
          : af__tr(@"请确认显示器在线，并用管理员权限保存配置。",
                   @"Make sure the display is connected and authorize saving the configuration.");
      oAlert = af__display_alert(af__tr(@"未能添加 HiDPI 档位", @"Could Not Add HiDPI Mode"), oDetails);
    }
    [oAlert runModal];
  });
}

static NSString *af__display_name(uint32 u32Id)
{
  for (NSScreen *oScreen in NSScreen.screens)
  {
    NSNumber *oNumber = oScreen.deviceDescription[@"NSScreenNumber"];
    if (oNumber.unsignedIntValue == u32Id)
    {
      return oScreen.localizedName;
    }
  }
  return [NSString stringWithFormat:@"%@ %u", af__tr(@"显示器", @"Display"), (unsigned)u32Id];
}

static void af__add_label(NSMenu *oMenu, NSString *oTitle)
{
  NSMenuItem *oItem = [oMenu addItemWithTitle:oTitle action:NULL keyEquivalent:@""];
  oItem.enabled = NO;
}

static BOOL af__read_size(NSString *oValue, af_phys_ui_cmd_st *pstCmd)
{
  NSCharacterSet *oSeparator = [NSCharacterSet characterSetWithCharactersInString:@"xX×*"];
  NSArray<NSString *> *oParts = [oValue componentsSeparatedByCharactersInSet:oSeparator];
  if (2u != oParts.count)
  {
    return NO;
  }
  NSScanner *oWidth = [NSScanner scannerWithString:oParts[0]];
  NSScanner *oHeight = [NSScanner scannerWithString:oParts[1]];
  int iWidth = 0;
  int iHeight = 0;
  if (![oWidth scanInt:&iWidth] || !oWidth.isAtEnd || ![oHeight scanInt:&iHeight]
      || !oHeight.isAtEnd || (iWidth < 360) || (iWidth > 3840) || (iHeight < 360) || (iHeight > 3840))
  {
    return NO;
  }
  pstCmd->u32W = (uint32)iWidth;
  pstCmd->u32H = (uint32)iHeight;
  return YES;
}

@interface AFDisplaysMenu : NSMenu <NSMenuDelegate>
- (void)selectMode:(NSMenuItem *)oItem;
- (void)addMode:(NSMenuItem *)oItem;
@end

@implementation AFDisplaysMenu

- (NSMenu *)modesForDisplay:(const af_disp_info_st *)pstD title:(NSString *)oTitle
{
  NSMenu *oModes = [[NSMenu alloc] initWithTitle:oTitle];
  oModes.autoenablesItems = NO;
  if (pstD->bHasCur)
  {
    af__add_label(oModes, [NSString stringWithFormat:@"%@ %@", af__tr(@"当前", @"Current"),
                            af__mode_title(&pstD->stCur)]);
    [oModes addItem:[NSMenuItem separatorItem]];
  }

  af_disp_mode_st astModes[AF_UI_MODE_CAP];
  uint32 u32Count = af_plat_disp_modes(pstD->u32Id, astModes, AF_UI_MODE_CAP);
  NSMutableSet<NSString *> *oSeen = [NSMutableSet set];
  af_phys_ui_cmd_st stCmd = {.u32Id = pstD->u32Id, .u32Vendor = pstD->u32Vendor,
                             .u32Model = pstD->u32Model, .u32Serial = pstD->u32Serial};

  for (uint32 i = 0u; i < u32Count; i++)
  {
    const af_disp_mode_st *pstM = &astModes[i];
    if (!pstM->bUsable || (MAX(pstM->u32Pw, pstM->u32Ph) < 1024u)
        || (MIN(pstM->u32Pw, pstM->u32Ph) < 720u))
    {
      continue;
    }
    NSString *oModeTitle = af__mode_title(pstM);
    if ([oSeen containsObject:oModeTitle])
    {
      continue;
    }
    [oSeen addObject:oModeTitle];
    stCmd.u32W = pstM->u32W;
    stCmd.u32H = pstM->u32H;
    stCmd.u32Pw = pstM->u32Pw;
    stCmd.u32Ph = pstM->u32Ph;
    stCmd.u32Hz100 = pstM->u32Hz100;
    NSMenuItem *oMode = [oModes addItemWithTitle:oModeTitle action:@selector(selectMode:)
                                   keyEquivalent:@""];
    oMode.target = self;
    oMode.representedObject = [NSValue valueWithBytes:&stCmd objCType:@encode(af_phys_ui_cmd_st)];
    oMode.state = pstD->bHasCur && af__same_mode(pstM, &pstD->stCur) ? NSControlStateValueOn
                                                                  : NSControlStateValueOff;
  }
  if (oSeen.count > 0u)
  {
    [oModes addItem:[NSMenuItem separatorItem]];
  }
  NSMenuItem *oAdd = [oModes addItemWithTitle:af__tr(@"添加 HiDPI 尺寸…", @"Add HiDPI Size…")
                                      action:@selector(addMode:) keyEquivalent:@""];
  oAdd.target = self;
  oAdd.enabled = !g_bInstallingMode;
  oAdd.representedObject = [NSValue valueWithBytes:&stCmd objCType:@encode(af_phys_ui_cmd_st)];
  return oModes;
}

- (void)menuNeedsUpdate:(NSMenu *)oMenu
{
  [oMenu removeAllItems];
  af_disp_info_st astDisplays[AF_DISP_MAX];
  uint32 u32Count = af_plat_disp_online(astDisplays, AF_DISP_MAX);
  for (uint32 i = 0u; i < u32Count; i++)
  {
    if (!af_plat_disp_can_manage(&astDisplays[i]))
    {
      continue;
    }
    NSString *oName = af__display_name(astDisplays[i].u32Id);
    NSMenuItem *oDisplay = [oMenu addItemWithTitle:oName action:NULL keyEquivalent:@""];
    oDisplay.submenu = [self modesForDisplay:&astDisplays[i] title:oName];
  }
  if (0 == oMenu.numberOfItems)
  {
    af__add_label(oMenu, af__tr(@"没有可切换的外接显示器", @"No External Display Available"));
  }
}

- (void)selectMode:(NSMenuItem *)oItem
{
  af_phys_ui_cmd_st stCmd;
  [oItem.representedObject getValue:&stCmd size:sizeof(stCmd)];
  stCmd.pfReply = af__mode_reply;
  int iRc = dm_queue_post_async(AF_LINK_DISP_PHYS_UI, &stCmd, sizeof(stCmd));
  if (DM_SUCCESS != iRc)
  {
    af__mode_reply(iRc);
  }
}

- (void)addMode:(NSMenuItem *)oItem
{
  if (g_bInstallingMode)
  {
    return;
  }
  af_phys_ui_cmd_st stCmd;
  [oItem.representedObject getValue:&stCmd size:sizeof(stCmd)];
  NSAlert *oAlert = af__display_alert(af__tr(@"添加 HiDPI 尺寸", @"Add HiDPI Size"),
      af__tr(@"输入你想看到的桌面尺寸，例如 1600×900 或 1280×720。保存需管理员授权。",
             @"Enter a desktop size such as 1600×900 or 1280×720. Saving requires administrator approval."));
  NSTextField *oInput = [[NSTextField alloc] initWithFrame:NSMakeRect(0.0, 0.0, 190.0, 24.0)];
  oInput.stringValue = @"1600×900";
  oInput.accessibilityLabel = af__tr(@"桌面尺寸", @"Desktop Size");
  oAlert.accessoryView = oInput;
  [oAlert addButtonWithTitle:af__tr(@"添加", @"Add")];
  [oAlert addButtonWithTitle:af__tr(@"取消", @"Cancel")];
  [oAlert.window setInitialFirstResponder:oInput];
  if (NSAlertFirstButtonReturn != [oAlert runModal])
  {
    return;
  }
  if (!af__read_size(oInput.stringValue, &stCmd))
  {
    NSAlert *oError = af__display_alert(af__tr(@"尺寸格式有误", @"Invalid Size"),
        af__tr(@"请输入「宽×高」，两项都须在 360 到 3840 之间。",
               @"Use width × height, with each number from 360 through 3840."));
    [oError runModal];
    return;
  }
  g_bInstallingMode = YES;
  stCmd.bAdd = DM_TRUE;
  stCmd.pfReply = af__add_reply;
  int iRc = dm_queue_post_async(AF_LINK_DISP_PHYS_UI, &stCmd, sizeof(stCmd));
  if (DM_SUCCESS != iRc)
  {
    af__add_reply(iRc);
  }
}

@end

NSMenu *af_shell_display_menu(void)
{
  AFDisplaysMenu *oMenu = [[AFDisplaysMenu alloc] initWithTitle:@"Displays"];
  oMenu.delegate = oMenu;
  oMenu.autoenablesItems = NO;
  return oMenu;
}
