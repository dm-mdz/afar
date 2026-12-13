/**
 ******************************************************************************
 * @file    af_win_clip.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AF-064 Windows 剪贴板 PNG 内存解码（GDI+ 动态加载）与 CF_DIB / PNG 双格式写入。
 ******************************************************************************
 */

#include "af_win_int.h"

#include <objidl.h>
#include <string.h>

#define AF_WIN_CLIP_PNG_MIN 24u
#define AF_WIN_CLIP_PNG_MAX (10u * 1024u * 1024u)
#define AF_WIN_CLIP_DIM_MAX 16384u
#define AF_WIN_CLIP_PIX_MAX (64ULL * 1024ULL * 1024ULL)
#define AF_WIN_CLIP_OPEN_TRIES 5u
#define AF_WIN_CLIP_OPEN_WAIT_MS 15u
#define AF_WIN_GDIP_LOCK_READ 1u
#define AF_WIN_GDIP_FMT_32ARGB 0x0026200A
#define AF_WIN_CLIP_TAG DM_MEM_TAG_JSON

typedef struct af__gdip_startup_in
{
  UINT32 u32Version;
  void *pvDebugEventCb;
  BOOL bSuppressBgThread;
  BOOL bSuppressExtCodecs;
} af__gdip_startup_in_st;

typedef struct af__gdip_rect
{
  INT X;
  INT Y;
  INT Width;
  INT Height;
} af__gdip_rect_st;

typedef struct af__gdip_bmp_data
{
  UINT Width;
  UINT Height;
  INT Stride;
  INT PixelFormat;
  VOID *Scan0;
  UINT_PTR Reserved;
} af__gdip_bmp_data_st;

typedef int(__stdcall *af_gdip_startup_fn)(ULONG_PTR *puTok, const af__gdip_startup_in_st *pstIn,
                                           void *pvOut);
typedef int(__stdcall *af_gdip_create_stream_fn)(IStream *pStream, void **ppBmp);
typedef int(__stdcall *af_gdip_get_dim_fn)(void *pImg, UINT *puVal);
typedef int(__stdcall *af_gdip_lock_bits_fn)(void *pBmp, const af__gdip_rect_st *pstRect,
                                             UINT uFlags, INT iFmt,
                                             af__gdip_bmp_data_st *pstData);
typedef int(__stdcall *af_gdip_unlock_bits_fn)(void *pBmp, af__gdip_bmp_data_st *pstData);
typedef int(__stdcall *af_gdip_dispose_fn)(void *pImg);
typedef HRESULT(__stdcall *af_create_stream_fn)(HGLOBAL hGlobal, BOOL fDeleteOnRelease,
                                                IStream **ppstm);

typedef struct af__win_clip_api
{
  bool_t bReady;
  ULONG_PTR uGdipToken;
  af_gdip_create_stream_fn pfCreateFromStream;
  af_gdip_get_dim_fn pfGetWidth;
  af_gdip_get_dim_fn pfGetHeight;
  af_gdip_lock_bits_fn pfLockBits;
  af_gdip_unlock_bits_fn pfUnlockBits;
  af_gdip_dispose_fn pfDisposeImage;
  af_create_stream_fn pfCreateStreamOnHGlobal;
} af__win_clip_api_st;

static INIT_ONCE g_stClipOnce = INIT_ONCE_STATIC_INIT;
static af__win_clip_api_st g_stClipApi;

static uint32 af__win_clip_be32(dm_in const uint8 *pu8P)
{
  return (((uint32)pu8P[0]) << 24) | (((uint32)pu8P[1]) << 16) | (((uint32)pu8P[2]) << 8) |
         (uint32)pu8P[3];
}

static bool_t af__win_clip_dims_ok(dm_in uint32 u32W, dm_in uint32 u32H)
{
  if ((0u == u32W) || (0u == u32H) || (u32W > AF_WIN_CLIP_DIM_MAX) || (u32H > AF_WIN_CLIP_DIM_MAX))
  {
    return DM_FALSE;
  }
  return (((uint64)u32W * (uint64)u32H) <= AF_WIN_CLIP_PIX_MAX) ? DM_TRUE : DM_FALSE;
}

static bool_t af__win_clip_check_png_hdr(dm_in const uint8 *pu8Png, dm_in uint32 u32Len)
{
  static const uint8 au8Sig[8] = {0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au};
  uint32 u32IhdrLen = 0u;
  uint32 u32W = 0u;
  uint32 u32H = 0u;

  if ((NULL == pu8Png) || (u32Len < AF_WIN_CLIP_PNG_MIN) || (u32Len > AF_WIN_CLIP_PNG_MAX))
  {
    return DM_FALSE;
  }
  if (0 != memcmp(pu8Png, au8Sig, sizeof(au8Sig)))
  {
    return DM_FALSE;
  }
  u32IhdrLen = af__win_clip_be32(pu8Png + 8);
  if ((13u != u32IhdrLen) || (0 != memcmp(pu8Png + 12, "IHDR", 4u)))
  {
    return DM_FALSE;
  }
  u32W = af__win_clip_be32(pu8Png + 16);
  u32H = af__win_clip_be32(pu8Png + 20);
  return af__win_clip_dims_ok(u32W, u32H);
}

static BOOL CALLBACK af__win_clip_init_cb(dm_io PINIT_ONCE pstOnce, dm_io PVOID pvParam,
                                          dm_out PVOID *ppvCtx)
{
  HMODULE hGdip = NULL;
  HMODULE hOle = NULL;
  af_gdip_startup_fn pfStartup = NULL;
  af__gdip_startup_in_st stIn;

  (void)pstOnce;
  (void)pvParam;
  (void)ppvCtx;
  hGdip = LoadLibraryW(L"gdiplus.dll");
  hOle = LoadLibraryW(L"ole32.dll");
  if ((NULL == hGdip) || (NULL == hOle))
  {
    return TRUE;
  }
  pfStartup = (af_gdip_startup_fn)GetProcAddress(hGdip, "GdiplusStartup");
  g_stClipApi.pfCreateFromStream =
      (af_gdip_create_stream_fn)GetProcAddress(hGdip, "GdipCreateBitmapFromStream");
  g_stClipApi.pfGetWidth = (af_gdip_get_dim_fn)GetProcAddress(hGdip, "GdipGetImageWidth");
  g_stClipApi.pfGetHeight = (af_gdip_get_dim_fn)GetProcAddress(hGdip, "GdipGetImageHeight");
  g_stClipApi.pfLockBits = (af_gdip_lock_bits_fn)GetProcAddress(hGdip, "GdipBitmapLockBits");
  g_stClipApi.pfUnlockBits = (af_gdip_unlock_bits_fn)GetProcAddress(hGdip, "GdipBitmapUnlockBits");
  g_stClipApi.pfDisposeImage = (af_gdip_dispose_fn)GetProcAddress(hGdip, "GdipDisposeImage");
  g_stClipApi.pfCreateStreamOnHGlobal =
      (af_create_stream_fn)GetProcAddress(hOle, "CreateStreamOnHGlobal");
  if ((NULL == pfStartup) || (NULL == g_stClipApi.pfCreateFromStream) ||
      (NULL == g_stClipApi.pfGetWidth) || (NULL == g_stClipApi.pfGetHeight) ||
      (NULL == g_stClipApi.pfLockBits) || (NULL == g_stClipApi.pfUnlockBits) ||
      (NULL == g_stClipApi.pfDisposeImage) || (NULL == g_stClipApi.pfCreateStreamOnHGlobal))
  {
    return TRUE;
  }
  memset(&stIn, 0, sizeof(stIn));
  stIn.u32Version = 1u;
  if (0 == pfStartup(&g_stClipApi.uGdipToken, &stIn, NULL))
  {
    g_stClipApi.bReady = DM_TRUE;
  }
  return TRUE;
}

static bool_t af__win_clip_ensure_api(void)
{
  (void)InitOnceExecuteOnce(&g_stClipOnce, af__win_clip_init_cb, NULL, NULL);
  return g_stClipApi.bReady;
}

static HGLOBAL af__win_clip_alloc_hglobal(dm_in const uint8 *pu8Data, dm_in uint32 u32Len)
{
  HGLOBAL hMem = NULL;
  void *pvDst = NULL;

  hMem = GlobalAlloc(GMEM_MOVEABLE, (SIZE_T)u32Len);
  if (NULL == hMem)
  {
    return NULL;
  }
  pvDst = GlobalLock(hMem);
  if (NULL == pvDst)
  {
    (void)GlobalFree(hMem);
    return NULL;
  }
  memcpy(pvDst, pu8Data, (size_t)u32Len);
  (void)GlobalUnlock(hMem);
  return hMem;
}

static int af__win_clip_make_stream(dm_in const uint8 *pu8Png, dm_in uint32 u32Len,
                                    dm_out IStream **ppStream)
{
  HGLOBAL hMem = NULL;
  HRESULT hr = S_OK;

  *ppStream = NULL;
  hMem = af__win_clip_alloc_hglobal(pu8Png, u32Len);
  if (NULL == hMem)
  {
    return DM_ALLOC;
  }
  hr = g_stClipApi.pfCreateStreamOnHGlobal(hMem, TRUE, ppStream);
  if (FAILED(hr) || (NULL == *ppStream))
  {
    (void)GlobalFree(hMem);
    *ppStream = NULL;
    return DM_IO;
  }
  return DM_SUCCESS;
}

static int af__win_clip_copy_dib(dm_in const af__gdip_bmp_data_st *pstData, dm_in uint32 u32W,
                                 dm_in uint32 u32H, dm_out uint8 **ppu8Dib,
                                 dm_out uint32 *pu32DibLen)
{
  uint32 u32RowBytes = u32W * 4u;
  uint32 u32PixBytes = u32RowBytes * u32H;
  uint32 u32Total = (uint32)sizeof(BITMAPINFOHEADER) + u32PixBytes;
  uint8 *pu8Dib = NULL;
  BITMAPINFOHEADER *pstHdr = NULL;
  uint8 *pu8Dst = NULL;
  uint32 u32DstY = 0u;
  int64 i64Stride = (int64)pstData->Stride;
  uint64 u64AbsStride = (i64Stride < 0) ? (uint64)(-i64Stride) : (uint64)i64Stride;

  if ((NULL == pstData->Scan0) || ((uint32)pstData->Width != u32W) ||
      ((uint32)pstData->Height != u32H) || (u64AbsStride < (uint64)u32RowBytes))
  {
    return DM_INVALID;
  }
  pu8Dib = (uint8 *)dm_malloc_tag(u32Total, AF_WIN_CLIP_TAG);
  if (NULL == pu8Dib)
  {
    return DM_ALLOC;
  }
  pstHdr = (BITMAPINFOHEADER *)(void *)pu8Dib;
  memset(pstHdr, 0, sizeof(*pstHdr));
  pstHdr->biSize = (DWORD)sizeof(BITMAPINFOHEADER);
  pstHdr->biWidth = (LONG)u32W;
  pstHdr->biHeight = (LONG)u32H;
  pstHdr->biPlanes = 1u;
  pstHdr->biBitCount = 32u;
  pstHdr->biCompression = BI_RGB;
  pstHdr->biSizeImage = (DWORD)u32PixBytes;
  pu8Dst = pu8Dib + sizeof(BITMAPINFOHEADER);
  for (u32DstY = 0u; u32DstY < u32H; u32DstY++)
  {
    uint32 u32SrcY = (u32H - 1u) - u32DstY;
    const uint8 *pu8SrcRow =
        (const uint8 *)pstData->Scan0 + ((ptrdiff_t)u32SrcY * (ptrdiff_t)pstData->Stride);
    memcpy(pu8Dst + ((size_t)u32DstY * (size_t)u32RowBytes), pu8SrcRow, (size_t)u32RowBytes);
  }
  *ppu8Dib = pu8Dib;
  *pu32DibLen = u32Total;
  return DM_SUCCESS;
}

int af_win_clip_png_to_dib(dm_in const uint8 *pu8Png, dm_in uint32 u32Len,
                           dm_out uint8 **ppu8Dib, dm_out uint32 *pu32DibLen)
{
  IStream *pStream = NULL;
  void *pBmp = NULL;
  UINT uW = 0u;
  UINT uH = 0u;
  af__gdip_rect_st stRect;
  af__gdip_bmp_data_st stData;
  int iRc = DM_SUCCESS;

  if ((NULL == ppu8Dib) || (NULL == pu32DibLen))
  {
    return DM_INVALID;
  }
  *ppu8Dib = NULL;
  *pu32DibLen = 0u;
  if (!af__win_clip_check_png_hdr(pu8Png, u32Len))
  {
    return DM_INVALID;
  }
  if (!af__win_clip_ensure_api())
  {
    return DM_IO;
  }
  iRc = af__win_clip_make_stream(pu8Png, u32Len, &pStream);
  if (DM_SUCCESS != iRc)
  {
    return iRc;
  }
  if ((0 != g_stClipApi.pfCreateFromStream(pStream, &pBmp)) || (NULL == pBmp))
  {
    (void)IStream_Release(pStream);
    return DM_INVALID;
  }
  if ((0 != g_stClipApi.pfGetWidth(pBmp, &uW)) || (0 != g_stClipApi.pfGetHeight(pBmp, &uH)) ||
      (!af__win_clip_dims_ok((uint32)uW, (uint32)uH)))
  {
    (void)g_stClipApi.pfDisposeImage(pBmp);
    (void)IStream_Release(pStream);
    return DM_INVALID;
  }
  stRect.X = 0;
  stRect.Y = 0;
  stRect.Width = (INT)uW;
  stRect.Height = (INT)uH;
  memset(&stData, 0, sizeof(stData));
  if (0 == g_stClipApi.pfLockBits(pBmp, &stRect, AF_WIN_GDIP_LOCK_READ, AF_WIN_GDIP_FMT_32ARGB,
                                  &stData))
  {
    iRc = af__win_clip_copy_dib(&stData, (uint32)uW, (uint32)uH, ppu8Dib, pu32DibLen);
    (void)g_stClipApi.pfUnlockBits(pBmp, &stData);
  }
  else
  {
    iRc = DM_INVALID;
  }
  (void)g_stClipApi.pfDisposeImage(pBmp);
  (void)IStream_Release(pStream);
  return iRc;
}

static bool_t af__win_clip_open_retry(void)
{
  uint32 u32Try = 0u;

  for (u32Try = 0u; u32Try < AF_WIN_CLIP_OPEN_TRIES; u32Try++)
  {
    if (OpenClipboard(NULL))
    {
      return DM_TRUE;
    }
    if ((u32Try + 1u) < AF_WIN_CLIP_OPEN_TRIES)
    {
      Sleep(AF_WIN_CLIP_OPEN_WAIT_MS);
    }
  }
  return DM_FALSE;
}

int af_plat_clipboard_set_png(dm_in const uint8 *pu8Png, dm_in uint32 u32Len)
{
  uint8 *pu8Dib = NULL;
  uint32 u32DibLen = 0u;
  HGLOBAL hDib = NULL;
  HGLOBAL hPng = NULL;
  UINT uPngFmt = 0u;
  bool_t bOk = DM_FALSE;
  int iRc = DM_SUCCESS;

  iRc = af_win_clip_png_to_dib(pu8Png, u32Len, &pu8Dib, &u32DibLen);
  if (DM_SUCCESS != iRc)
  {
    return iRc;
  }
  hDib = af__win_clip_alloc_hglobal(pu8Dib, u32DibLen);
  dm_free_tag(pu8Dib);
  hPng = af__win_clip_alloc_hglobal(pu8Png, u32Len);
  if ((NULL == hDib) || (NULL == hPng))
  {
    if (NULL != hDib) { (void)GlobalFree(hDib); }
    if (NULL != hPng) { (void)GlobalFree(hPng); }
    return DM_IO;
  }
  uPngFmt = RegisterClipboardFormatW(L"PNG");
  if (!af__win_clip_open_retry())
  {
    (void)GlobalFree(hDib);
    (void)GlobalFree(hPng);
    return DM_IO;
  }
  if (EmptyClipboard())
  {
    if (NULL != SetClipboardData(CF_DIB, hDib))
    {
      hDib = NULL;
      bOk = DM_TRUE;
    }
    if (bOk && (0u != uPngFmt) && (NULL != SetClipboardData(uPngFmt, hPng)))
    {
      hPng = NULL;
    }
  }
  (void)CloseClipboard();
  if (NULL != hDib) { (void)GlobalFree(hDib); }
  if (NULL != hPng) { (void)GlobalFree(hPng); }
  return bOk ? DM_SUCCESS : DM_IO;
}
