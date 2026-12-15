/**
 ******************************************************************************
 * @file    af_plat_clip.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AF-064 macOS 剪贴板 PNG 立即解码校验（ImageIO）与线程安全 Pasteboard C API 写入。
 ******************************************************************************
 */

#include <dm.h>
#include "plat/af_plat.h"
#include "plat/af_objc_undef.h"

#import <ApplicationServices/ApplicationServices.h>
#import <CoreFoundation/CoreFoundation.h>
#import <ImageIO/ImageIO.h>

#include <pthread.h>
#include <string.h>

#define AF_MAC_CLIP_PNG_MIN 24u
#define AF_MAC_CLIP_PNG_MAX (10u * 1024u * 1024u)
#define AF_MAC_CLIP_DIM_MAX 16384u
#define AF_MAC_CLIP_PIX_MAX (64ULL * 1024ULL * 1024ULL)

static pthread_mutex_t g_stMacClipMtx = PTHREAD_MUTEX_INITIALIZER;

static uint32 af__mac_clip_be32(dm_in const uint8 *pu8P)
{
  return (((uint32)pu8P[0]) << 24) | (((uint32)pu8P[1]) << 16) | (((uint32)pu8P[2]) << 8) |
         (uint32)pu8P[3];
}

static bool_t af__mac_clip_dims_ok(dm_in uint32 u32W, dm_in uint32 u32H)
{
  if ((0u == u32W) || (0u == u32H) || (u32W > AF_MAC_CLIP_DIM_MAX) || (u32H > AF_MAC_CLIP_DIM_MAX))
  {
    return DM_FALSE;
  }
  return (((uint64)u32W * (uint64)u32H) <= AF_MAC_CLIP_PIX_MAX) ? DM_TRUE : DM_FALSE;
}

static bool_t af__mac_clip_check_png_hdr(dm_in const uint8 *pu8Png, dm_in uint32 u32Len)
{
  static const uint8 au8Sig[8] = {0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au};
  uint32 u32IhdrLen = 0u;
  uint32 u32W = 0u;
  uint32 u32H = 0u;

  if ((NULL == pu8Png) || (u32Len < AF_MAC_CLIP_PNG_MIN) || (u32Len > AF_MAC_CLIP_PNG_MAX))
  {
    return DM_FALSE;
  }
  if (0 != memcmp(pu8Png, au8Sig, sizeof(au8Sig)))
  {
    return DM_FALSE;
  }
  u32IhdrLen = af__mac_clip_be32(pu8Png + 8);
  if ((13u != u32IhdrLen) || (0 != memcmp(pu8Png + 12, "IHDR", 4u)))
  {
    return DM_FALSE;
  }
  u32W = af__mac_clip_be32(pu8Png + 16);
  u32H = af__mac_clip_be32(pu8Png + 20);
  return af__mac_clip_dims_ok(u32W, u32H);
}

static bool_t af__mac_clip_verify_decode(dm_in CFDataRef pData)
{
  const void *apKeys[1] = {kCGImageSourceShouldCacheImmediately};
  const void *apVals[1] = {kCFBooleanTrue};
  CFDictionaryRef pOpts = NULL;
  CGImageSourceRef pSrc = NULL;
  CGImageRef pImg = NULL;
  size_t uW = 0u;
  size_t uH = 0u;

  pSrc = CGImageSourceCreateWithData(pData, NULL);
  if (NULL == pSrc)
  {
    return DM_FALSE;
  }
  pOpts = CFDictionaryCreate(kCFAllocatorDefault, apKeys, apVals, 1,
                             &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  pImg = CGImageSourceCreateImageAtIndex(pSrc, 0u, pOpts);
  if (NULL != pOpts)
  {
    CFRelease(pOpts);
  }
  CFRelease(pSrc);
  if (NULL == pImg)
  {
    return DM_FALSE;
  }
  uW = CGImageGetWidth(pImg);
  uH = CGImageGetHeight(pImg);
  CGImageRelease(pImg);
  if ((uW > AF_MAC_CLIP_DIM_MAX) || (uH > AF_MAC_CLIP_DIM_MAX))
  {
    return DM_FALSE;
  }
  return af__mac_clip_dims_ok((uint32)uW, (uint32)uH);
}

static int af__mac_clip_write_pb(dm_in CFDataRef pData)
{
  PasteboardRef pPb = NULL;
  OSStatus iSt = noErr;

  (void)pthread_mutex_lock(&g_stMacClipMtx);
  iSt = PasteboardCreate(kPasteboardClipboard, &pPb);
  if ((noErr == iSt) && (NULL != pPb))
  {
    iSt = PasteboardClear(pPb);
    if (noErr == iSt)
    {
      iSt = PasteboardPutItemFlavor(pPb, (PasteboardItemID)1, CFSTR("public.png"), pData, 0u);
    }
    CFRelease(pPb);
  }
  else
  {
    iSt = -1;
  }
  (void)pthread_mutex_unlock(&g_stMacClipMtx);
  return (noErr == iSt) ? DM_SUCCESS : DM_IO;
}

int af_plat_clipboard_set_png(dm_in const uint8 *pu8Png, dm_in uint32 u32Len)
{
  CFDataRef pData = NULL;
  int iRc = DM_INVALID;

  if (!af__mac_clip_check_png_hdr(pu8Png, u32Len))
  {
    return DM_INVALID;
  }
  pData = CFDataCreate(kCFAllocatorDefault, pu8Png, (CFIndex)u32Len);
  if (NULL == pData)
  {
    return DM_INVALID;
  }
  if (af__mac_clip_verify_decode(pData))
  {
    iRc = af__mac_clip_write_pb(pData);
  }
  CFRelease(pData);
  return iRc;
}

void af_plat_set_clip_hook(dm_in af_plat_clip_png_fn pfFn)
{
  (void)pfFn;
}
