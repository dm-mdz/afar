/**
 ******************************************************************************
 * @file    af_win_clip.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AF-064 Windows 剪贴板 PNG 内存解码（GDI+ 动态加载）与 CF_DIB / PNG 双格式写入。
 ******************************************************************************
 */

#define DM_LOG_MOD "win_clip"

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

static uint8 af__win_clip_blend_white(dm_in uint8 u8Ch, dm_in uint8 u8Alpha)
{
  if (255u == u8Alpha)
  {
    return u8Ch;
  }
  if (0u == u8Alpha)
  {
    return 255u;
  }
  return (uint8)((((uint32)u8Ch * (uint32)u8Alpha) + (255u * (255u - (uint32)u8Alpha)) + 127u) /
                 255u);
}

static int af__win_clip_copy_dib(dm_in const af__gdip_bmp_data_st *pstData, dm_in uint32 u32W,
                                 dm_in uint32 u32H, dm_out uint8 **ppu8Dib,
                                 dm_out uint32 *pu32DibLen)
{
  uint32 u32SrcRowBytes = u32W * 4u;
  uint32 u32DstRowBytes = ((u32W * 3u) + 3u) & ~3u;
  uint32 u32PixBytes = u32DstRowBytes * u32H;
  uint32 u32Total = (uint32)sizeof(BITMAPINFOHEADER) + u32PixBytes;
  uint8 *pu8Dib = NULL;
  BITMAPINFOHEADER *pstHdr = NULL;
  uint8 *pu8Dst = NULL;
  uint32 u32DstY = 0u;
  int64 i64Stride = (int64)pstData->Stride;
  uint64 u64AbsStride = (i64Stride < 0) ? (uint64)(-i64Stride) : (uint64)i64Stride;

  if ((NULL == pstData->Scan0) || ((uint32)pstData->Width != u32W) ||
      ((uint32)pstData->Height != u32H) || (u64AbsStride < (uint64)u32SrcRowBytes))
  {
    return DM_INVALID;
  }
  pu8Dib = (uint8 *)dm_calloc_tag(1u, u32Total, AF_WIN_CLIP_TAG);
  if (NULL == pu8Dib)
  {
    return DM_ALLOC;
  }
  pstHdr = (BITMAPINFOHEADER *)(void *)pu8Dib;
  pstHdr->biSize = (DWORD)sizeof(BITMAPINFOHEADER);
  pstHdr->biWidth = (LONG)u32W;
  pstHdr->biHeight = (LONG)u32H;
  pstHdr->biPlanes = 1u;
  pstHdr->biBitCount = 24u;
  pstHdr->biCompression = BI_RGB;
  pstHdr->biSizeImage = (DWORD)u32PixBytes;
  pu8Dst = pu8Dib + sizeof(BITMAPINFOHEADER);
  for (u32DstY = 0u; u32DstY < u32H; u32DstY++)
  {
    uint32 u32SrcY = (u32H - 1u) - u32DstY;
    const uint8 *pu8SrcRow =
        (const uint8 *)pstData->Scan0 + ((ptrdiff_t)u32SrcY * (ptrdiff_t)pstData->Stride);
    uint8 *pu8DstRow = pu8Dst + ((size_t)u32DstY * (size_t)u32DstRowBytes);
    uint32 u32X = 0u;
    for (u32X = 0u; u32X < u32W; u32X++)
    {
      const uint8 *pu8Px = pu8SrcRow + ((size_t)u32X * 4u);
      uint8 *pu8Out = pu8DstRow + ((size_t)u32X * 3u);
      uint8 u8A = pu8Px[3];
      pu8Out[0] = af__win_clip_blend_white(pu8Px[0], u8A);
      pu8Out[1] = af__win_clip_blend_white(pu8Px[1], u8A);
      pu8Out[2] = af__win_clip_blend_white(pu8Px[2], u8A);
    }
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
  int iGdipSt = 0;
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
    DM_LOG_WARN("clipboard GDI+/ole32 init failed gle=%lu", (unsigned long)GetLastError());
    return DM_IO;
  }
  iRc = af__win_clip_make_stream(pu8Png, u32Len, &pStream);
  if (DM_SUCCESS != iRc)
  {
    DM_LOG_WARN("clipboard IStream create failed rc=%d gle=%lu", iRc, (unsigned long)GetLastError());
    return iRc;
  }
  iGdipSt = g_stClipApi.pfCreateFromStream(pStream, &pBmp);
  if ((0 != iGdipSt) || (NULL == pBmp))
  {
    DM_LOG_WARN("GdipCreateBitmapFromStream failed st=%d png=%uB", iGdipSt, (unsigned)u32Len);
    (void)IStream_Release(pStream);
    return DM_INVALID;
  }
  if ((0 != g_stClipApi.pfGetWidth(pBmp, &uW)) || (0 != g_stClipApi.pfGetHeight(pBmp, &uH)) ||
      (!af__win_clip_dims_ok((uint32)uW, (uint32)uH)))
  {
    DM_LOG_WARN("clipboard invalid decoded dims %ux%u", (unsigned)uW, (unsigned)uH);
    (void)g_stClipApi.pfDisposeImage(pBmp);
    (void)IStream_Release(pStream);
    return DM_INVALID;
  }
  stRect.X = 0;
  stRect.Y = 0;
  stRect.Width = (INT)uW;
  stRect.Height = (INT)uH;
  memset(&stData, 0, sizeof(stData));
  iGdipSt = g_stClipApi.pfLockBits(pBmp, &stRect, AF_WIN_GDIP_LOCK_READ, AF_WIN_GDIP_FMT_32ARGB,
                                   &stData);
  if (0 == iGdipSt)
  {
    iRc = af__win_clip_copy_dib(&stData, (uint32)uW, (uint32)uH, ppu8Dib, pu32DibLen);
    (void)g_stClipApi.pfUnlockBits(pBmp, &stData);
  }
  else
  {
    DM_LOG_WARN("GdipBitmapLockBits failed st=%d %ux%u", iGdipSt, (unsigned)uW, (unsigned)uH);
    iRc = DM_INVALID;
  }
  (void)g_stClipApi.pfDisposeImage(pBmp);
  (void)IStream_Release(pStream);
  return iRc;
}

static HWND af__win_clip_create_owner_wnd(void)
{
  HWND hWnd = CreateWindowExW(0u, L"STATIC", L"", 0u, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);

  if (NULL != hWnd)
  {
    return hWnd;
  }
  DM_LOG_WARN("CreateWindowExW(HWND_MESSAGE) failed gle=%lu, trying fallback",
              (unsigned long)GetLastError());
  hWnd = CreateWindowExW(0u, L"STATIC", L"", 0u, 0, 0, 0, 0, NULL, NULL, NULL, NULL);
  if (NULL == hWnd)
  {
    DM_LOG_WARN("CreateWindowExW fallback failed gle=%lu", (unsigned long)GetLastError());
  }
  return hWnd;
}

static bool_t af__win_clip_open_retry(dm_in HWND hClipWnd)
{
  uint32 u32Try = 0u;
  DWORD dwLastErr = 0u;

  for (u32Try = 0u; u32Try < AF_WIN_CLIP_OPEN_TRIES; u32Try++)
  {
    if (OpenClipboard(hClipWnd))
    {
      return DM_TRUE;
    }
    dwLastErr = GetLastError();
    if ((u32Try + 1u) < AF_WIN_CLIP_OPEN_TRIES)
    {
      Sleep(AF_WIN_CLIP_OPEN_WAIT_MS);
    }
  }
  DM_LOG_WARN("OpenClipboard failed after %u tries gle=%lu", (unsigned)AF_WIN_CLIP_OPEN_TRIES,
              (unsigned long)dwLastErr);
  return DM_FALSE;
}

static bool_t af__win_clip_commit(dm_in HWND hClipWnd, dm_io HGLOBAL *phDib, dm_io HGLOBAL *phPng,
                                  dm_out bool_t *pbPngSet)
{
  UINT uPngFmt = RegisterClipboardFormatW(L"PNG");
  bool_t bOk = DM_FALSE;

  *pbPngSet = DM_FALSE;
  if (!af__win_clip_open_retry(hClipWnd))
  {
    return DM_FALSE;
  }
  if (!EmptyClipboard())
  {
    DM_LOG_WARN("EmptyClipboard failed gle=%lu", (unsigned long)GetLastError());
    (void)CloseClipboard();
    return DM_FALSE;
  }
  if (NULL != SetClipboardData(CF_DIB, *phDib))
  {
    *phDib = NULL;
    bOk = DM_TRUE;
  }
  else
  {
    DM_LOG_WARN("SetClipboardData(CF_DIB) failed gle=%lu", (unsigned long)GetLastError());
  }
  if (bOk && (0u != uPngFmt))
  {
    if (NULL != SetClipboardData(uPngFmt, *phPng))
    {
      *phPng = NULL;
      *pbPngSet = DM_TRUE;
    }
    else
    {
      DM_LOG_WARN("SetClipboardData(PNG) failed gle=%lu", (unsigned long)GetLastError());
    }
  }
  (void)CloseClipboard();
  return bOk;
}

int af_plat_clipboard_set_png(dm_in const uint8 *pu8Png, dm_in uint32 u32Len)
{
  uint8 *pu8Dib = NULL;
  uint32 u32DibLen = 0u;
  uint32 u32W = 0u;
  uint32 u32H = 0u;
  HGLOBAL hDib = NULL;
  HGLOBAL hPng = NULL;
  HWND hClipWnd = NULL;
  bool_t bPngSet = DM_FALSE;
  bool_t bOk = DM_FALSE;
  int iRc = DM_SUCCESS;

  iRc = af_win_clip_png_to_dib(pu8Png, u32Len, &pu8Dib, &u32DibLen);
  if (DM_SUCCESS != iRc)
  {
    DM_LOG_WARN("clipboard png decode failed rc=%d png=%uB", iRc, (unsigned)u32Len);
    return iRc;
  }
  u32W = (uint32)((const BITMAPINFOHEADER *)(const void *)pu8Dib)->biWidth;
  u32H = (uint32)((const BITMAPINFOHEADER *)(const void *)pu8Dib)->biHeight;
  hDib = af__win_clip_alloc_hglobal(pu8Dib, u32DibLen);
  dm_free_tag(pu8Dib);
  hPng = af__win_clip_alloc_hglobal(pu8Png, u32Len);
  if ((NULL == hDib) || (NULL == hPng))
  {
    DM_LOG_WARN("clipboard GlobalAlloc failed gle=%lu dib=%uB png=%uB",
                (unsigned long)GetLastError(), (unsigned)u32DibLen, (unsigned)u32Len);
    if (NULL != hDib)
    {
      (void)GlobalFree(hDib);
    }
    if (NULL != hPng)
    {
      (void)GlobalFree(hPng);
    }
    return DM_IO;
  }
  hClipWnd = af__win_clip_create_owner_wnd();
  bOk = af__win_clip_commit(hClipWnd, &hDib, &hPng, &bPngSet);
  if (NULL != hClipWnd)
  {
    (void)DestroyWindow(hClipWnd);
  }
  if (NULL != hDib)
  {
    (void)GlobalFree(hDib);
  }
  if (NULL != hPng)
  {
    (void)GlobalFree(hPng);
  }
  if (bOk)
  {
    DM_LOG_INFO("clipboard image set: %ux%u png=%uB dib=%uB png_fmt=%d", (unsigned)u32W,
                (unsigned)u32H, (unsigned)u32Len, (unsigned)u32DibLen, bPngSet ? 1 : 0);
  }
  return bOk ? DM_SUCCESS : DM_IO;
}
