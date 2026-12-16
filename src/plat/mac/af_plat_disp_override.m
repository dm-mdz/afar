/**
 *******************************************************************************
 * @file    af_plat_disp_override.m
 * @brief   给实体显示器追加 HiDPI 尺寸，保留现有 macOS 显示器配置。
 *******************************************************************************
 */

#include "base/af_rt.h"
#include "plat/af_plat.h"
#include "plat/af_objc_undef.h"

#import <CommonCrypto/CommonDigest.h>
#import <Foundation/Foundation.h>

#include <string.h>

static NSString *const kAfScaleResolutions = @"scale-resolutions";
static const NSUInteger kAfOverrideMaxBytes = 48u * 1024u;

static NSString *af__override_digest(NSData *oData)
{
  if (nil == oData)
  {
    return @"missing";
  }
  unsigned char aucHash[CC_SHA256_DIGEST_LENGTH];
  CC_SHA256(oData.bytes, (CC_LONG)oData.length, aucHash);
  NSMutableString *oHex = [NSMutableString stringWithCapacity:2u * sizeof(aucHash)];
  for (NSUInteger i = 0u; i < sizeof(aucHash); i++)
  {
    [oHex appendFormat:@"%02x", (unsigned)aucHash[i]];
  }
  return oHex;
}

/* The override stores big-endian backing-pixel dimensions and scaled-mode tags. */
static NSArray<NSData *> *af__hidpi_records(uint32 u32W, uint32 u32H)
{
  uint32 au32Words[] = {CFSwapInt32HostToBig(u32W * 2u), CFSwapInt32HostToBig(u32H * 2u),
                      CFSwapInt32HostToBig(1u), CFSwapInt32HostToBig(0x00200000u)};
  return @[[NSData dataWithBytes:au32Words length:3u * sizeof(au32Words[0])],
           [NSData dataWithBytes:au32Words length:sizeof(au32Words)]];
}

static int af__merge_override(NSData *oOld, uint32 u32Vendor, uint32 u32Model,
                              uint32 u32W, uint32 u32H, NSData **poNew)
{
  NSMutableDictionary *oPlist = [NSMutableDictionary dictionary];
  if (nil != oOld)
  {
    id oRoot = [NSPropertyListSerialization propertyListWithData:oOld
                                                         options:NSPropertyListMutableContainers
                                                          format:NULL error:nil];
    if (![oRoot isKindOfClass:[NSDictionary class]])
    {
      return DM_INVALID;
    }
    oPlist = oRoot;
  }
  id oPrevious = oPlist[kAfScaleResolutions];
  if ((nil != oPrevious) && ![oPrevious isKindOfClass:[NSArray class]])
  {
    return DM_INVALID;
  }
  NSMutableArray *oResolutions = [oPrevious mutableCopy] ?: [NSMutableArray array];
  for (NSData *oRecord in af__hidpi_records(u32W, u32H))
  {
    if (![oResolutions containsObject:oRecord])
    {
      [oResolutions addObject:oRecord];
    }
  }
  if ((nil != oPrevious) && [oResolutions isEqualToArray:oPrevious])
  {
    return DM_EXISTS;
  }
  oPlist[kAfScaleResolutions] = oResolutions;
  oPlist[@"DisplayVendorID"] = oPlist[@"DisplayVendorID"] ?: @(u32Vendor);
  oPlist[@"DisplayProductID"] = oPlist[@"DisplayProductID"] ?: @(u32Model);
  *poNew = [NSPropertyListSerialization dataWithPropertyList:oPlist
                                                   format:NSPropertyListXMLFormat_v1_0
                                                  options:0 error:nil];
  if ((nil == *poNew) || ((*poNew).length > kAfOverrideMaxBytes))
  {
    return AF_ERR_TOO_BIG;
  }
  return DM_SUCCESS;
}

static NSString *af__override_script(uint32 u32Vendor, uint32 u32Model, NSData *oOld, NSData *oNew)
{
  /* Only unsigned IDs, a digest and Base64 enter the privileged shell command. */
  return [NSString stringWithFormat:
      @"set -eu\n"
       "dir=/Library\n"
       "for part in Displays Contents Resources Overrides DisplayVendorID-%x; do\n"
       "  dir=\"$dir/$part\"\n"
       "  test ! -L \"$dir\"\n"
       "  if test ! -d \"$dir\"; then /bin/mkdir -m 755 \"$dir\"; fi\n"
       "  test \"$(/usr/bin/stat -f %%u \"$dir\")\" = 0\n"
       "  perm=$(/usr/bin/stat -f %%Lp \"$dir\")\n"
       "  test \"$((0$perm & 022))\" = 0\n"
       "done\n"
       "target=\"$dir/DisplayProductID-%x\"\n"
       "umask 077\n"
       "temp=$(/usr/bin/mktemp \"$dir/.afar-hidpi.XXXXXXXX\")\n"
       "trap '/bin/rm -f \"$temp\"' EXIT\n"
       "/usr/bin/base64 -D > \"$temp\" <<'AFAR_PLIST'\n%@\nAFAR_PLIST\n"
       "/usr/bin/plutil -lint \"$temp\" >/dev/null\n"
       "/bin/chmod 644 \"$temp\"\n"
       "test ! -L \"$target\"\n"
       "digest=missing\n"
       "if test -e \"$target\"; then\n"
       "  test -f \"$target\"\n"
       "  test \"$(/usr/bin/stat -f %%u \"$target\")\" = 0\n"
       "  digest=$(/usr/bin/shasum -a 256 < \"$target\")\n"
       "  digest=${digest%%%% *}\n"
       "fi\n"
       "test \"$digest\" = '%@' || { echo AFAR_OVERRIDE_CHANGED >&2; exit 21; }\n"
       "/bin/mv -f \"$temp\" \"$target\"\n",
      (unsigned)u32Vendor, (unsigned)u32Model, [oNew base64EncodedStringWithOptions:0],
      af__override_digest(oOld)];
}

static int af__authorize_override(NSString *oScript)
{
  NSString *oEscaped = [oScript stringByReplacingOccurrencesOfString:@"\\" withString:@"\\\\"];
  oEscaped = [oEscaped stringByReplacingOccurrencesOfString:@"\"" withString:@"\\\""];
  oEscaped = [oEscaped stringByReplacingOccurrencesOfString:@"\n" withString:@"\\n"];
  NSString *oExpr = [NSString stringWithFormat:@"do shell script \"%@\" with administrator privileges",
                                              oEscaped];
  if (atomic_load(&g_bAfQuitting))
  {
    return AF_ERR_CANCELED;
  }
  const char *apcArgv[] = {"/usr/bin/osascript", "-e", oExpr.UTF8String, NULL};
  char acOut[512];
  int iExit = -1;
  int iRc = af_plat_run_cmd_cancellable(apcArgv, NULL, &g_bAfQuitting, acOut, sizeof(acOut),
                                       120000u, &iExit);
  if (DM_SUCCESS != iRc)
  {
    return iRc;
  }
  if (0 == iExit)
  {
    return DM_SUCCESS;
  }
  if (NULL != strstr(acOut, "(-128)"))
  {
    return AF_ERR_CANCELED;
  }
  return (NULL != strstr(acOut, "AFAR_OVERRIDE_CHANGED")) ? AF_ERR_AGAIN : DM_IO;
}

static NSData *af__read_override(uint32 u32Vendor, uint32 u32Model, int *piStatus)
{
  NSString *oPath = [NSString stringWithFormat:
      @"/Library/Displays/Contents/Resources/Overrides/DisplayVendorID-%x/DisplayProductID-%x",
      (unsigned)u32Vendor, (unsigned)u32Model];
  NSError *oError = nil;
  NSDictionary *oInfo = [[NSFileManager defaultManager] attributesOfItemAtPath:oPath error:&oError];
  *piStatus = DM_SUCCESS;
  if (nil == oInfo)
  {
    if (![oError.domain isEqualToString:NSCocoaErrorDomain]
        || ((NSFileNoSuchFileError != oError.code) && (NSFileReadNoSuchFileError != oError.code)))
    {
      *piStatus = DM_IO;
    }
    return nil;
  }
  if (![oInfo.fileType isEqualToString:NSFileTypeRegular] || (oInfo.fileSize > kAfOverrideMaxBytes))
  {
    *piStatus = DM_INVALID;
    return nil;
  }
  NSData *oData = [NSData dataWithContentsOfFile:oPath options:0 error:nil];
  if ((nil == oData) || (oData.length > kAfOverrideMaxBytes))
  {
    *piStatus = DM_IO;
  }
  return oData;
}

static int af__install_queued(uint32 u32Vendor, uint32 u32Model, uint32 u32W, uint32 u32H)
{
  int iStatus = DM_SUCCESS;
  NSData *oOld = af__read_override(u32Vendor, u32Model, &iStatus);
  NSData *oNew = nil;
  if (DM_SUCCESS == iStatus)
  {
    iStatus = af__merge_override(oOld, u32Vendor, u32Model, u32W, u32H, &oNew);
  }
  if (DM_SUCCESS != iStatus)
  {
    return iStatus;
  }
  return af__authorize_override(af__override_script(u32Vendor, u32Model, oOld, oNew));
}

int af_plat_disp_add_hidpi(const af_disp_info_st *pstDisp, uint32 u32W, uint32 u32H,
                           af_hidpi_install_cb pfDone)
{
  if ((NULL == pfDone) || !af_plat_disp_can_manage(pstDisp)
      || (u32W < 360u) || (u32W > 3840u) || (u32H < 360u) || (u32H > 3840u))
  {
    return DM_INVALID;
  }
  uint32 u32Vendor = pstDisp->u32Vendor;
  uint32 u32Model = pstDisp->u32Model;
  static dispatch_once_t tOnce;
  static dispatch_queue_t oQueue;
  dispatch_once(&tOnce, ^{
    oQueue = dispatch_queue_create("io.github.dmmdz.afar.hidpi", DISPATCH_QUEUE_SERIAL);
  });
  dispatch_async(oQueue, ^{
    @autoreleasepool
    {
      pfDone(af__install_queued(u32Vendor, u32Model, u32W, u32H));
    }
  });
  return DM_SUCCESS;
}
