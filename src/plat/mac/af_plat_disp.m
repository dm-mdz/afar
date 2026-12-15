/**
 ******************************************************************************
 * @file    af_plat_disp.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   macOS 公开 CoreGraphics 显示器枚举、模式切换、镜像与变更监听实现。
 ******************************************************************************
 */

#define DM_LOG_MOD "plat_disp"

#include <dm.h>
#include <dm/link.h>
#include <dm/log.h>
#include "plat/af_plat.h"
#include "plat/mac/private/af_priv_internal.h"
#include "plat/af_objc_undef.h"

#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>

#include <math.h>
#include <os/lock.h>
#include <stdio.h>
#include <string.h>

typedef struct af__disp_name_entry
{
  uint32 u32Id;
  char acName[65];
} af__disp_name_entry_st;

static uint g_uiDispWatchLink = 0u;
static bool_t g_bDispWatching = DM_FALSE;
static os_unfair_lock g_stDispNameLock = OS_UNFAIR_LOCK_INIT;
static af__disp_name_entry_st g_astDispNames[AF_DISP_MAX];
static uint32 g_u32DispNameCnt = 0u;

void af_plat_disp_refresh_names_on_main(void)
{
  af__disp_name_entry_st astTmp[AF_DISP_MAX];
  uint32 u32Cnt = 0u;

  if (![NSThread isMainThread])
  {
    return;
  }
  memset(astTmp, 0, sizeof(astTmp));
  @autoreleasepool
  {
    NSArray<NSScreen *> *oScreens = [NSScreen screens];
    for (NSScreen *oScr in oScreens)
    {
      if (u32Cnt >= AF_DISP_MAX)
      {
        break;
      }
      NSDictionary *oDesc = [oScr deviceDescription];
      NSNumber *oNum = [oDesc objectForKey:@"NSScreenNumber"];
      NSString *oName = [oScr localizedName];
      if (nil == oNum)
      {
        continue;
      }
      astTmp[u32Cnt].u32Id = (uint32)[oNum unsignedIntValue];
      if ((nil != oName) && (oName.length > 0u))
      {
        snprintf(astTmp[u32Cnt].acName, sizeof(astTmp[u32Cnt].acName), "%s", oName.UTF8String);
      }
      u32Cnt++;
    }
  }
  os_unfair_lock_lock(&g_stDispNameLock);
  memcpy(g_astDispNames, astTmp, sizeof(astTmp));
  g_u32DispNameCnt = u32Cnt;
  os_unfair_lock_unlock(&g_stDispNameLock);
}

static void af__disp_refresh_names_cb(dm_io void *pvCtx)
{
  (void)pvCtx;
  af_plat_disp_refresh_names_on_main();
}

static void af__disp_lookup_name(dm_in uint32 u32Id, dm_in bool_t bBuiltin, dm_out char *pcOut,
                                 dm_in size_t uCap)
{
  uint32 i = 0u;
  bool_t bFound = DM_FALSE;

  if ((NULL == pcOut) || (0u == uCap))
  {
    return;
  }
  pcOut[0] = '\0';
  os_unfair_lock_lock(&g_stDispNameLock);
  for (i = 0u; i < g_u32DispNameCnt; i++)
  {
    if ((g_astDispNames[i].u32Id == u32Id) && ('\0' != g_astDispNames[i].acName[0]))
    {
      snprintf(pcOut, uCap, "%s", g_astDispNames[i].acName);
      bFound = DM_TRUE;
      break;
    }
  }
  os_unfair_lock_unlock(&g_stDispNameLock);
  if (!bFound)
  {
    if (bBuiltin)
    {
      snprintf(pcOut, uCap, "Built-in Display");
    }
    else
    {
      snprintf(pcOut, uCap, "Display %u", (unsigned)u32Id);
    }
  }
}

static void af__fill_mode(CGDisplayModeRef pMode, af_disp_mode_st *pstOut)
{
  memset(pstOut, 0, sizeof(*pstOut));
  if (NULL == pMode)
  {
    return;
  }
  pstOut->u32W = (uint32)CGDisplayModeGetWidth(pMode);
  pstOut->u32H = (uint32)CGDisplayModeGetHeight(pMode);
  pstOut->u32Pw = (uint32)CGDisplayModeGetPixelWidth(pMode);
  pstOut->u32Ph = (uint32)CGDisplayModeGetPixelHeight(pMode);
  pstOut->u32Hz100 = (uint32)(CGDisplayModeGetRefreshRate(pMode) * 100.0 + 0.5);
  pstOut->bUsable = CGDisplayModeIsUsableForDesktopGUI(pMode) ? DM_TRUE : DM_FALSE;
}

uint32 af_plat_disp_online(af_disp_info_st *pastOut, uint32 u32Cap)
{
  CGDirectDisplayID aIds[AF_DISP_MAX];
  uint32_t u32Cnt = 0u;
  uint32 i = 0u;

  if ((NULL == pastOut) || (0u == u32Cap))
  {
    return 0u;
  }
  if (kCGErrorSuccess != CGGetOnlineDisplayList(AF_DISP_MAX, aIds, &u32Cnt))
  {
    return 0u;
  }
  if (u32Cnt > u32Cap)
  {
    u32Cnt = u32Cap;
  }
  for (i = 0u; i < u32Cnt; i++)
  {
    CGDirectDisplayID uId = aIds[i];
    CGDirectDisplayID uMirror = CGDisplayMirrorsDisplay(uId);
    CGDisplayModeRef pCur = CGDisplayCopyDisplayMode(uId);
    CGRect stBounds = CGDisplayBounds(uId);
    memset(&pastOut[i], 0, sizeof(pastOut[i]));
    pastOut[i].u32Id = uId;
    CFUUIDRef uuid = CGDisplayCreateUUIDFromDisplayID(uId);
    if (uuid)
    {
      CFUUIDBytes bytes = CFUUIDGetUUIDBytes(uuid);
      memcpy(pastOut[i].au8Uuid, &bytes, sizeof(bytes));
      CFRelease(uuid);
    }
    pastOut[i].u32Vendor = CGDisplayVendorNumber(uId);
    pastOut[i].u32Model = CGDisplayModelNumber(uId);
    pastOut[i].u32Serial = CGDisplaySerialNumber(uId);
    pastOut[i].bBuiltin = CGDisplayIsBuiltin(uId) ? DM_TRUE : DM_FALSE;
    pastOut[i].u32MirrorOf = (kCGNullDirectDisplay == uMirror) ? 0u : uMirror;
    pastOut[i].i32X = (int32)llround(stBounds.origin.x);
    pastOut[i].i32Y = (int32)llround(stBounds.origin.y);
    pastOut[i].u32BoundW = (stBounds.size.width > 0.0) ? (uint32)llround(stBounds.size.width) : 0u;
    pastOut[i].u32BoundH = (stBounds.size.height > 0.0) ? (uint32)llround(stBounds.size.height) : 0u;
    pastOut[i].u32UnitNum = CGDisplayUnitNumber(uId);
    pastOut[i].bMain = CGDisplayIsMain(uId) ? DM_TRUE : DM_FALSE;
    pastOut[i].bInactive = CGDisplayIsActive(uId) ? DM_FALSE : DM_TRUE;
    pastOut[i].bInMirrorSet = CGDisplayIsInMirrorSet(uId) ? DM_TRUE : DM_FALSE;
    af__disp_lookup_name(uId, pastOut[i].bBuiltin, pastOut[i].acName, sizeof(pastOut[i].acName));
    if (NULL != pCur)
    {
      af__fill_mode(pCur, &pastOut[i].stCur);
      pastOut[i].bHasCur = DM_TRUE;
      CGDisplayModeRelease(pCur);
    }
    else if ((!pastOut[i].bInactive) && (pastOut[i].u32BoundW > 0u) && (pastOut[i].u32BoundH > 0u))
    {
      pastOut[i].stCur.u32W = pastOut[i].u32BoundW;
      pastOut[i].stCur.u32H = pastOut[i].u32BoundH;
      pastOut[i].stCur.u32Pw = pastOut[i].u32BoundW;
      pastOut[i].stCur.u32Ph = pastOut[i].u32BoundH;
      pastOut[i].stCur.bUsable = DM_TRUE;
      pastOut[i].bHasCur = DM_TRUE;
    }
  }
  return u32Cnt;
}

uint32 af_plat_disp_modes(uint32 u32DispId, af_disp_mode_st *pastOut, uint32 u32Cap)
{
  CFDictionaryRef pOpts = NULL;
  CFArrayRef pArr = NULL;
  CFIndex iCnt = 0;
  CFIndex i = 0;
  uint32 u32Out = 0u;

  if ((NULL == pastOut) || (0u == u32Cap))
  {
    return 0u;
  }
  const void *apK[1] = {kCGDisplayShowDuplicateLowResolutionModes};
  const void *apV[1] = {kCFBooleanTrue};
  pOpts = CFDictionaryCreate(kCFAllocatorDefault, apK, apV, 1, &kCFTypeDictionaryKeyCallBacks,
                             &kCFTypeDictionaryValueCallBacks);
  pArr = CGDisplayCopyAllDisplayModes(u32DispId, pOpts);
  if (NULL != pOpts) { CFRelease(pOpts); }
  if (NULL == pArr)
  {
    return 0u;
  }
  iCnt = CFArrayGetCount(pArr);
  for (i = 0; (i < iCnt) && (u32Out < u32Cap); i++)
  {
    CGDisplayModeRef pM = (CGDisplayModeRef)CFArrayGetValueAtIndex(pArr, i);
    af__fill_mode(pM, &pastOut[u32Out++]);
  }
  CFRelease(pArr);
  return u32Out;
}

static bool_t af__disp_has_high_hz(dm_in CGDirectDisplayID uId)
{
  CGDisplayModeRef pCur = CGDisplayCopyDisplayMode(uId);
  CFArrayRef pArr = NULL;
  CFIndex i = 0;

  if (NULL != pCur)
  {
    double dHz = CGDisplayModeGetRefreshRate(pCur);
    CGDisplayModeRelease(pCur);
    if (dHz >= 110.0)
    {
      return DM_TRUE;
    }
  }
  pArr = CGDisplayCopyAllDisplayModes(uId, NULL);
  if (NULL == pArr)
  {
    return DM_FALSE;
  }
  for (i = 0; i < CFArrayGetCount(pArr); i++)
  {
    CGDisplayModeRef pM = (CGDisplayModeRef)CFArrayGetValueAtIndex(pArr, i);
    if ((NULL != pM) && (CGDisplayModeGetRefreshRate(pM) >= 110.0))
    {
      CFRelease(pArr);
      return DM_TRUE;
    }
  }
  CFRelease(pArr);
  return DM_FALSE;
}

uint16 af_plat_disp_max_fps(dm_in uint32 u32DispId)
{
  CGDirectDisplayID aIds[AF_DISP_MAX];
  uint32_t u32Cnt = 0u;
  uint32 i = 0u;

  if (0u != u32DispId)
  {
    return af__disp_has_high_hz((CGDirectDisplayID)u32DispId) ? 120u : 60u;
  }
  if (kCGErrorSuccess == CGGetOnlineDisplayList(AF_DISP_MAX, aIds, &u32Cnt))
  {
    for (i = 0u; i < u32Cnt; i++)
    {
      if (CGDisplayIsActive(aIds[i]) && af__disp_has_high_hz(aIds[i]))
      {
        return 120u;
      }
    }
  }
  if (@available(macOS 13.0, *))
  {
    if (af_plat_has_virtual_display())
    {
      return 120u;
    }
  }
  return 60u;
}

bool_t af_plat_disp_can_manage(const af_disp_info_st *pstDisp)
{
  if ((NULL == pstDisp) || (0u == pstDisp->u32Id) || pstDisp->bBuiltin
      || (0u == pstDisp->u32Vendor) || (pstDisp->u32Vendor > UINT16_MAX)
      || (pstDisp->u32Model > UINT16_MAX)
      || ((0x4D50u == pstDisp->u32Vendor) && (1u == pstDisp->u32Model)))
  {
    return DM_FALSE;
  }
  return (CGDisplayIsActive(pstDisp->u32Id) && !CGDisplayIsInMirrorSet(pstDisp->u32Id))
             ? DM_TRUE : DM_FALSE;
}

static BOOL af__matches_mode(CGDisplayModeRef pMode, const af_disp_mode_st *pstWant, BOOL bExact)
{
  if ((CGDisplayModeGetWidth(pMode) != pstWant->u32W)
      || (CGDisplayModeGetHeight(pMode) != pstWant->u32H)
      || ((0u != pstWant->u32Pw) && (CGDisplayModeGetPixelWidth(pMode) != pstWant->u32Pw)))
  {
    return NO;
  }
  if (!bExact)
  {
    return YES;
  }
  af_disp_mode_st stMode;
  af__fill_mode(pMode, &stMode);
  return stMode.bUsable && (stMode.u32Pw == pstWant->u32Pw) && (stMode.u32Ph == pstWant->u32Ph)
         && (stMode.u32Hz100 == pstWant->u32Hz100);
}

static CGDisplayModeRef af__find_cg_mode(uint32 u32DispId, const af_disp_mode_st *pstWant,
                                         BOOL bExact)
{
  const void *apK[1] = {kCGDisplayShowDuplicateLowResolutionModes};
  const void *apV[1] = {kCFBooleanTrue};
  CFDictionaryRef pOpts = CFDictionaryCreate(kCFAllocatorDefault, apK, apV, 1,
                                             &kCFTypeDictionaryKeyCallBacks,
                                             &kCFTypeDictionaryValueCallBacks);
  CFArrayRef pArr = CGDisplayCopyAllDisplayModes(u32DispId, pOpts);
  CGDisplayModeRef pFound = NULL;

  if (NULL != pOpts) { CFRelease(pOpts); }
  if (NULL == pArr) { return NULL; }
  for (CFIndex i = 0; i < CFArrayGetCount(pArr); i++)
  {
    CGDisplayModeRef pM = (CGDisplayModeRef)CFArrayGetValueAtIndex(pArr, i);
    if (af__matches_mode(pM, pstWant, bExact))
    {
      pFound = CGDisplayModeRetain(pM);
      break;
    }
  }
  CFRelease(pArr);
  return pFound;
}

int af_plat_disp_set_mode(uint32 u32DispId, const af_disp_mode_st *pstWant, bool_t bAllowCgsFallback)
{
  CGDisplayModeRef pMode = NULL;
  CGError eErr = kCGErrorFailure;

  if (NULL == pstWant)
  {
    return DM_INVALID;
  }
  pMode = af__find_cg_mode(u32DispId, pstWant, NO);
  if (NULL != pMode)
  {
    eErr = CGDisplaySetDisplayMode(u32DispId, pMode, NULL);
    CGDisplayModeRelease(pMode);
    if (kCGErrorSuccess == eErr)
    {
      DM_LOG_INFO("set_mode disp=%u %ux%u (%ux%u) ok", (unsigned)u32DispId, (unsigned)pstWant->u32W,
                  (unsigned)pstWant->u32H, (unsigned)pstWant->u32Pw, (unsigned)pstWant->u32Ph);
      return DM_SUCCESS;
    }
    DM_LOG_WARN("set_mode CG failed disp=%u %ux%u err=%d fallback=%d", (unsigned)u32DispId,
                (unsigned)pstWant->u32W, (unsigned)pstWant->u32H, (int)eErr,
                (int)bAllowCgsFallback);
  }
  if (bAllowCgsFallback)
  {
    int iCgsRc = af_priv_cgs_set_mode(u32DispId, pstWant);
    if (DM_SUCCESS != iCgsRc)
    {
      DM_LOG_WARN("set_mode CGS fallback failed disp=%u %ux%u rc=%d", (unsigned)u32DispId,
                  (unsigned)pstWant->u32W, (unsigned)pstWant->u32H, iCgsRc);
    }
    else
    {
      DM_LOG_INFO("set_mode CGS fallback ok disp=%u %ux%u", (unsigned)u32DispId,
                  (unsigned)pstWant->u32W, (unsigned)pstWant->u32H);
    }
    return iCgsRc;
  }
  DM_LOG_WARN("set_mode failed disp=%u %ux%u (%ux%u)", (unsigned)u32DispId, (unsigned)pstWant->u32W,
              (unsigned)pstWant->u32H, (unsigned)pstWant->u32Pw, (unsigned)pstWant->u32Ph);
  return DM_FAILD;
}

int af_plat_disp_set_exact_mode(uint32 u32DispId, const af_disp_mode_st *pstWant)
{
  if ((NULL == pstWant) || !CGDisplayIsActive(u32DispId) || CGDisplayIsInMirrorSet(u32DispId))
  {
    return DM_INVALID;
  }
  CGDisplayModeRef pMode = af__find_cg_mode(u32DispId, pstWant, YES);
  if (NULL == pMode)
  {
    DM_LOG_WARN("set_exact_mode not found disp=%u %ux%u (%ux%u@%u)", (unsigned)u32DispId,
                (unsigned)pstWant->u32W, (unsigned)pstWant->u32H, (unsigned)pstWant->u32Pw,
                (unsigned)pstWant->u32Ph, (unsigned)pstWant->u32Hz100);
    return DM_NOT_FOUND;
  }
  CGError eErr = CGDisplaySetDisplayMode(u32DispId, pMode, NULL);
  CGDisplayModeRelease(pMode);
  if (kCGErrorSuccess != eErr)
  {
    DM_LOG_WARN("set_exact_mode CG failed disp=%u %ux%u err=%d", (unsigned)u32DispId,
                (unsigned)pstWant->u32W, (unsigned)pstWant->u32H, (int)eErr);
    return DM_FAILD;
  }
  pMode = CGDisplayCopyDisplayMode(u32DispId);
  BOOL bApplied = (NULL != pMode) && af__matches_mode(pMode, pstWant, YES);
  if (NULL != pMode)
  {
    CGDisplayModeRelease(pMode);
  }
  if (!bApplied)
  {
    DM_LOG_WARN("set_exact_mode verify mismatch disp=%u %ux%u", (unsigned)u32DispId,
                (unsigned)pstWant->u32W, (unsigned)pstWant->u32H);
    return DM_FAILD;
  }
  DM_LOG_INFO("set_exact_mode disp=%u %ux%u (%ux%u) ok", (unsigned)u32DispId,
              (unsigned)pstWant->u32W, (unsigned)pstWant->u32H, (unsigned)pstWant->u32Pw,
              (unsigned)pstWant->u32Ph);
  return DM_SUCCESS;
}

int af_plat_disp_set_hidpi_unmirrored(uint32 u32DispId, uint32 u32W, uint32 u32H)
{
  af_disp_mode_st stWant;
  CGDisplayModeRef pMode = NULL;
  CGDisplayConfigRef pCfg = NULL;

  memset(&stWant, 0, sizeof(stWant));
  stWant.u32W = u32W;
  stWant.u32H = u32H;
  stWant.u32Pw = u32W * 2u;
  stWant.u32Ph = u32H * 2u;
  pMode = af__find_cg_mode(u32DispId, &stWant, NO);
  if (NULL == pMode)
  {
    DM_LOG_WARN("set_hidpi_unmirrored mode not found disp=%u %ux%u", (unsigned)u32DispId,
                (unsigned)u32W, (unsigned)u32H);
    return DM_NOT_FOUND;
  }
  if (kCGErrorSuccess != CGBeginDisplayConfiguration(&pCfg))
  {
    CGDisplayModeRelease(pMode);
    DM_LOG_WARN("set_hidpi_unmirrored begin cfg failed disp=%u", (unsigned)u32DispId);
    return DM_FAILD;
  }
  if ((kCGErrorSuccess != CGConfigureDisplayMirrorOfDisplay(pCfg, u32DispId, kCGNullDirectDisplay))
      || (kCGErrorSuccess != CGConfigureDisplayWithDisplayMode(pCfg, u32DispId, pMode, NULL)))
  {
    CGDisplayModeRelease(pMode);
    (void)CGCancelDisplayConfiguration(pCfg);
    DM_LOG_WARN("set_hidpi_unmirrored cfg failed disp=%u %ux%u", (unsigned)u32DispId,
                (unsigned)u32W, (unsigned)u32H);
    return DM_FAILD;
  }
  CGDisplayModeRelease(pMode);
  if (kCGErrorSuccess != CGCompleteDisplayConfiguration(pCfg, kCGConfigurePermanently))
  {
    DM_LOG_WARN("set_hidpi_unmirrored commit failed disp=%u %ux%u", (unsigned)u32DispId,
                (unsigned)u32W, (unsigned)u32H);
    return DM_FAILD;
  }
  DM_LOG_INFO("set_hidpi_unmirrored disp=%u %ux%u ok", (unsigned)u32DispId, (unsigned)u32W,
              (unsigned)u32H);
  return DM_SUCCESS;
}

typedef struct af__disp_keep_ext
{
  CGDirectDisplayID uId;
  int32 i32X;
  int32 i32Y;
} af__disp_keep_ext_st;

static uint32 af__disp_snapshot_ext(dm_in uint32 u32DispId, dm_in uint32 u32MasterId,
                                    dm_out af__disp_keep_ext_st *pastOut, dm_in uint32 u32Cap)
{
  CGDirectDisplayID aIds[AF_DISP_MAX];
  uint32_t u32Cnt = 0u;
  uint32 u32Keep = 0u;
  uint32 i = 0u;

  if ((0u == u32MasterId) || (NULL == pastOut) || (0u == u32Cap))
  {
    return 0u;
  }
  if (kCGErrorSuccess != CGGetOnlineDisplayList(AF_DISP_MAX, aIds, &u32Cnt))
  {
    return 0u;
  }
  for (i = 0u; (i < u32Cnt) && (u32Keep < u32Cap); i++)
  {
    CGDirectDisplayID uId = aIds[i];
    if ((uId == u32DispId) || (uId == u32MasterId))
    {
      continue;
    }
    if (CGDisplayIsActive(uId) && (!CGDisplayIsInMirrorSet(uId))
        && (kCGNullDirectDisplay == CGDisplayMirrorsDisplay(uId)))
    {
      CGRect stB = CGDisplayBounds(uId);
      pastOut[u32Keep].uId = uId;
      pastOut[u32Keep].i32X = (int32)llround(stB.origin.x);
      pastOut[u32Keep].i32Y = (int32)llround(stB.origin.y);
      u32Keep++;
    }
  }
  return u32Keep;
}

static void af__disp_restore_dragged_ext(dm_in const af__disp_keep_ext_st *pastKeep,
                                         dm_in uint32 u32KeepCnt)
{
  CGDisplayConfigRef pFix = NULL;
  bool_t bNeedFix = DM_FALSE;
  uint32 i = 0u;

  for (i = 0u; i < u32KeepCnt; i++)
  {
    if ((kCGNullDirectDisplay != CGDisplayMirrorsDisplay(pastKeep[i].uId))
        || CGDisplayIsInMirrorSet(pastKeep[i].uId))
    {
      bNeedFix = DM_TRUE;
      break;
    }
  }
  if ((!bNeedFix) || (kCGErrorSuccess != CGBeginDisplayConfiguration(&pFix)))
  {
    return;
  }
  for (i = 0u; i < u32KeepCnt; i++)
  {
    if ((kCGNullDirectDisplay != CGDisplayMirrorsDisplay(pastKeep[i].uId))
        || CGDisplayIsInMirrorSet(pastKeep[i].uId))
    {
      (void)CGConfigureDisplayMirrorOfDisplay(pFix, pastKeep[i].uId, kCGNullDirectDisplay);
      (void)CGConfigureDisplayOrigin(pFix, pastKeep[i].uId, pastKeep[i].i32X, pastKeep[i].i32Y);
    }
  }
  (void)CGCompleteDisplayConfiguration(pFix, kCGConfigurePermanently);
}

int af_plat_disp_mirror(uint32 u32DispId, uint32 u32MasterId)
{
  CGDisplayConfigRef pCfg = NULL;
  CGDirectDisplayID uMaster = (0u == u32MasterId) ? kCGNullDirectDisplay : u32MasterId;
  af__disp_keep_ext_st astKeep[AF_DISP_MAX];
  uint32 u32KeepCnt = af__disp_snapshot_ext(u32DispId, u32MasterId, astKeep, AF_DISP_MAX);
  uint32 i = 0u;

  if (kCGErrorSuccess != CGBeginDisplayConfiguration(&pCfg))
  {
    return DM_FAILD;
  }
  if (kCGErrorSuccess != CGConfigureDisplayMirrorOfDisplay(pCfg, u32DispId, uMaster))
  {
    (void)CGCancelDisplayConfiguration(pCfg);
    return DM_FAILD;
  }
  for (i = 0u; i < u32KeepCnt; i++)
  {
    (void)CGConfigureDisplayMirrorOfDisplay(pCfg, astKeep[i].uId, kCGNullDirectDisplay);
  }
  if (kCGErrorSuccess != CGCompleteDisplayConfiguration(pCfg, kCGConfigurePermanently))
  {
    DM_LOG_WARN("mirror commit failed disp=%u root=%u", (unsigned)u32DispId, (unsigned)u32MasterId);
    return DM_FAILD;
  }
  if (u32KeepCnt > 0u)
  {
    af__disp_restore_dragged_ext(astKeep, u32KeepCnt);
  }
  DM_LOG_INFO("mirror disp=%u root=%u ok", (unsigned)u32DispId, (unsigned)u32MasterId);
  return DM_SUCCESS;
}

static bool_t af__disp_origins_match(dm_in const af_plat_disp_origin_st *pastItems,
                                     dm_in uint32 u32Count)
{
  uint32 i = 0u;

  for (i = 0u; i < u32Count; i++)
  {
    CGRect stB;
    bool_t bWantMain = DM_FALSE;
    if (!pastItems[i].bSetOrigin)
    {
      continue;
    }
    stB = CGDisplayBounds((CGDirectDisplayID)pastItems[i].u32DispId);
    bWantMain = ((0 == pastItems[i].i32X) && (0 == pastItems[i].i32Y)) ? DM_TRUE : DM_FALSE;
    if (((int32)llround(stB.origin.x) != pastItems[i].i32X)
        || ((int32)llround(stB.origin.y) != pastItems[i].i32Y)
        || (bWantMain != (CGDisplayIsMain((CGDirectDisplayID)pastItems[i].u32DispId) ? DM_TRUE : DM_FALSE)))
    {
      return DM_FALSE;
    }
  }
  return DM_TRUE;
}

static int af__disp_commit_layout(dm_in const af_plat_disp_origin_st *pastItems,
                                  dm_in uint32 u32Count, dm_in bool_t bOriginsOnly)
{
  CGDisplayConfigRef pCfg = NULL;
  uint32 i = 0u;

  if (kCGErrorSuccess != CGBeginDisplayConfiguration(&pCfg))
  {
    return DM_FAILD;
  }
  for (i = 0u; i < u32Count; i++)
  {
    CGDirectDisplayID uId = (CGDirectDisplayID)pastItems[i].u32DispId;
    if (0u == uId)
    {
      (void)CGCancelDisplayConfiguration(pCfg);
      return DM_INVALID;
    }
    if ((!bOriginsOnly) && (pastItems[i].bUnmirror || pastItems[i].u32MirrorOf) &&
        (kCGErrorSuccess != CGConfigureDisplayMirrorOfDisplay(pCfg, uId, pastItems[i].u32MirrorOf)))
    {
      (void)CGCancelDisplayConfiguration(pCfg);
      return DM_FAILD;
    }
    if (pastItems[i].bSetOrigin &&
        (kCGErrorSuccess != CGConfigureDisplayOrigin(pCfg, uId, pastItems[i].i32X, pastItems[i].i32Y)))
    {
      (void)CGCancelDisplayConfiguration(pCfg);
      return DM_FAILD;
    }
  }
  return (kCGErrorSuccess == CGCompleteDisplayConfiguration(pCfg, kCGConfigurePermanently))
             ? DM_SUCCESS
             : DM_FAILD;
}

int af_plat_disp_apply_layout(dm_in const af_plat_disp_origin_st *pastItems, dm_in uint32 u32Count)
{
  int iRc = DM_SUCCESS;
  bool_t bHasOrigins = DM_FALSE;
  uint32 i = 0u;

  if ((NULL == pastItems) || (0u == u32Count))
  {
    return DM_INVALID;
  }
  for (i = 0u; i < u32Count; i++)
  {
    if (pastItems[i].bSetOrigin)
    {
      bHasOrigins = DM_TRUE;
      break;
    }
  }
  iRc = af__disp_commit_layout(pastItems, u32Count, DM_FALSE);
  if ((DM_SUCCESS == iRc) && bHasOrigins && (!af__disp_origins_match(pastItems, u32Count)))
  {
    /* 主屏切换在单次事务内易触发 WindowServer 回退副屏坐标；二阶段锁回精确原点 */
    (void)af__disp_commit_layout(pastItems, u32Count, DM_TRUE);
  }
  if (DM_SUCCESS != iRc)
  {
    DM_LOG_WARN("apply_layout cnt=%u failed rc=%d", (unsigned)u32Count, iRc);
  }
  else
  {
    DM_LOG_INFO("apply_layout cnt=%u ok", (unsigned)u32Count);
  }
  return iRc;
}

static void af__disp_reconf_cb(CGDirectDisplayID uDisp, CGDisplayChangeSummaryFlags uFlags,
                               void *pvUser)
{
  (void)uDisp;
  (void)uFlags;
  (void)pvUser;
  af_plat_run_on_main(af__disp_refresh_names_cb, NULL);
  if (0u != g_uiDispWatchLink)
  {
    (void)dm_queue_post_async(g_uiDispWatchLink, NULL, 0u);
  }
}

void af_plat_disp_watch_start(uint uiLinkID)
{
  g_uiDispWatchLink = uiLinkID;
  af_plat_run_on_main(af__disp_refresh_names_cb, NULL);
  if (!g_bDispWatching)
  {
    (void)CGDisplayRegisterReconfigurationCallback(af__disp_reconf_cb, NULL);
    g_bDispWatching = DM_TRUE;
  }
}

void af_plat_disp_watch_stop(void)
{
  if (g_bDispWatching)
  {
    (void)CGDisplayRemoveReconfigurationCallback(af__disp_reconf_cb, NULL);
    g_bDispWatching = DM_FALSE;
  }
  g_uiDispWatchLink = 0u;
}
