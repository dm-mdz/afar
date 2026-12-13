/**
 ******************************************************************************
 * @file    af_win_cursor.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Windows DXGI 三态硬件光标合成器（COLOR / MONOCHROME / MASKED_COLOR）与 D3D11 叠加。
 ******************************************************************************
 */

#define DM_LOG_MOD "win_cursor"

#include "af_win_int.h"
#include <dm/module.h>
#include "af_modules.h"

#include <d3d11.h>
#include <dxgi1_2.h>

#include <string.h>

#define AF_CUR_TYPE_MONOCHROME   1u
#define AF_CUR_TYPE_COLOR        2u
#define AF_CUR_TYPE_MASKED_COLOR 4u

typedef struct af_win_cursor_shape
{
  uint32 u32Type;
  uint32 u32Width;
  uint32 u32Height;
  uint32 u32Pitch;
  int32 i32PosX;
  int32 i32PosY;
  bool_t bVisible;
  const uint8 *pu8Data;
  uint32 u32DataLen;
} af_win_cursor_shape_st;

typedef struct af_win_bgra_frame
{
  uint8 *pu8Data;
  uint32 u32Width;
  uint32 u32Height;
  uint32 u32Pitch;
} af_win_bgra_frame_st;

typedef struct af_win_cursor_ctx
{
  uint8 *pu8ShapeBuf;
  uint32 u32BufCap;
  uint32 u32DataLen;
  uint32 u32Type;
  uint32 u32Width;
  uint32 u32Height;
  uint32 u32Pitch;
  int32 i32PosX;
  int32 i32PosY;
  bool_t bVisible;
  ID3D11Texture2D *pStaging;
  uint32 u32StgW;
  uint32 u32StgH;
} af_win_cursor_ctx_st;

/* ============================ 纯逻辑三态像素合成（GV-5 导出验证） ============================ */

static void af__cur_blend_color_px(dm_io uint8 au8Dst[4], dm_in const uint8 au8Src[4])
{
  uint32 u32A = (uint32)au8Src[3];

  if (0u == u32A)
  {
    return;
  }
  if (255u == u32A)
  {
    au8Dst[0] = au8Src[0];
    au8Dst[1] = au8Src[1];
    au8Dst[2] = au8Src[2];
    au8Dst[3] = 0xFFu;
    return;
  }
  au8Dst[0] = (uint8)(((uint32)au8Src[0] * u32A + (uint32)au8Dst[0] * (255u - u32A) + 127u) / 255u);
  au8Dst[1] = (uint8)(((uint32)au8Src[1] * u32A + (uint32)au8Dst[1] * (255u - u32A) + 127u) / 255u);
  au8Dst[2] = (uint8)(((uint32)au8Src[2] * u32A + (uint32)au8Dst[2] * (255u - u32A) + 127u) / 255u);
  au8Dst[3] = 0xFFu;
}

static void af__cur_blend_mono_px(dm_io uint8 au8Dst[4], dm_in bool_t bAndBit,
                                  dm_in bool_t bXorBit)
{
  uint8 u8And = bAndBit ? 0xFFu : 0x00u;
  uint8 u8Xor = bXorBit ? 0xFFu : 0x00u;

  au8Dst[0] = (uint8)((au8Dst[0] & u8And) ^ u8Xor);
  au8Dst[1] = (uint8)((au8Dst[1] & u8And) ^ u8Xor);
  au8Dst[2] = (uint8)((au8Dst[2] & u8And) ^ u8Xor);
  au8Dst[3] = 0xFFu;
}

static void af__cur_blend_masked_px(dm_io uint8 au8Dst[4], dm_in const uint8 au8Src[4])
{
  if (0u == au8Src[3])
  {
    au8Dst[0] = au8Src[0];
    au8Dst[1] = au8Src[1];
    au8Dst[2] = au8Src[2];
    au8Dst[3] = 0xFFu;
  }
  else
  {
    au8Dst[0] = (uint8)(au8Dst[0] ^ au8Src[0]);
    au8Dst[1] = (uint8)(au8Dst[1] ^ au8Src[1]);
    au8Dst[2] = (uint8)(au8Dst[2] ^ au8Src[2]);
    au8Dst[3] = 0xFFu;
  }
}

static bool_t af__cur_clip_rect(dm_in uint32 u32FrameW, dm_in uint32 u32FrameH,
                                dm_in const af_win_cursor_shape_st *pstS, dm_out int32 ai32Out[4])
{
  int32 i32EffH = (AF_CUR_TYPE_MONOCHROME == pstS->u32Type) ? (int32)(pstS->u32Height / 2u)
                                                            : (int32)pstS->u32Height;
  int32 i32X0 = (pstS->i32PosX > 0) ? pstS->i32PosX : 0;
  int32 i32Y0 = (pstS->i32PosY > 0) ? pstS->i32PosY : 0;
  int32 i32X1 = pstS->i32PosX + (int32)pstS->u32Width;
  int32 i32Y1 = pstS->i32PosY + i32EffH;

  if (i32X1 > (int32)u32FrameW)
  {
    i32X1 = (int32)u32FrameW;
  }
  if (i32Y1 > (int32)u32FrameH)
  {
    i32Y1 = (int32)u32FrameH;
  }
  if ((i32X0 >= i32X1) || (i32Y0 >= i32Y1) || (i32EffH <= 0))
  {
    return DM_FALSE;
  }
  ai32Out[0] = i32X0;
  ai32Out[1] = i32Y0;
  ai32Out[2] = i32X1;
  ai32Out[3] = i32Y1;
  return DM_TRUE;
}

static bool_t af__cur_validate_shape(dm_in const af_win_cursor_shape_st *pstS)
{
  uint32 u32Need = 0u;

  if ((NULL == pstS->pu8Data) || (0u == pstS->u32Width) || (0u == pstS->u32Height) ||
      (0u == pstS->u32Pitch))
  {
    return DM_FALSE;
  }
  if (AF_CUR_TYPE_MONOCHROME == pstS->u32Type)
  {
    if ((0u != (pstS->u32Height & 1u)) || (pstS->u32Pitch < ((pstS->u32Width + 7u) / 8u)))
    {
      return DM_FALSE;
    }
  }
  else if ((AF_CUR_TYPE_COLOR == pstS->u32Type) || (AF_CUR_TYPE_MASKED_COLOR == pstS->u32Type))
  {
    if (pstS->u32Pitch < (pstS->u32Width * 4u))
    {
      return DM_FALSE;
    }
  }
  else
  {
    return DM_FALSE;
  }
  u32Need = pstS->u32Pitch * pstS->u32Height;
  return (pstS->u32DataLen >= u32Need) ? DM_TRUE : DM_FALSE;
}

static void af__cur_blend_row(dm_io uint8 *pu8DstRow, dm_in const af_win_cursor_shape_st *pstS,
                              dm_in int32 i32Sy, dm_in int32 i32X0, dm_in int32 i32X1)
{
  uint32 u32MonoH = pstS->u32Height / 2u;
  int32 i32Dx = 0;

  for (i32Dx = i32X0; i32Dx < i32X1; i32Dx++)
  {
    uint32 u32Sx = (uint32)(i32Dx - pstS->i32PosX);
    uint8 *pu8Dst = pu8DstRow + ((size_t)i32Dx * 4u);

    if (AF_CUR_TYPE_MONOCHROME == pstS->u32Type)
    {
      uint8 u8Mask = (uint8)(0x80u >> (u32Sx & 7u));
      size_t uAndOff = (size_t)i32Sy * pstS->u32Pitch + (u32Sx >> 3);
      size_t uXorOff = (size_t)((uint32)i32Sy + u32MonoH) * pstS->u32Pitch + (u32Sx >> 3);
      bool_t bAnd = (0u != (pstS->pu8Data[uAndOff] & u8Mask)) ? DM_TRUE : DM_FALSE;
      bool_t bXor = (0u != (pstS->pu8Data[uXorOff] & u8Mask)) ? DM_TRUE : DM_FALSE;
      af__cur_blend_mono_px(pu8Dst, bAnd, bXor);
    }
    else
    {
      const uint8 *pu8Src = pstS->pu8Data + ((size_t)i32Sy * pstS->u32Pitch) + ((size_t)u32Sx * 4u);
      if (AF_CUR_TYPE_COLOR == pstS->u32Type)
      {
        af__cur_blend_color_px(pu8Dst, pu8Src);
      }
      else
      {
        af__cur_blend_masked_px(pu8Dst, pu8Src);
      }
    }
  }
}

int af_win_cursor_blend_bgra(dm_io af_win_bgra_frame_st *pstFrame,
                             dm_in const af_win_cursor_shape_st *pstShape)
{
  int32 ai32Clip[4] = {0, 0, 0, 0};
  int32 i32Dy = 0;

  if ((NULL == pstFrame) || (NULL == pstShape) || (NULL == pstFrame->pu8Data) ||
      (0u == pstFrame->u32Width) || (0u == pstFrame->u32Height) ||
      (pstFrame->u32Pitch < (pstFrame->u32Width * 4u)))
  {
    return DM_INVALID;
  }
  if (!pstShape->bVisible)
  {
    return DM_SUCCESS;
  }
  if (!af__cur_validate_shape(pstShape))
  {
    return DM_INVALID;
  }
  if (!af__cur_clip_rect(pstFrame->u32Width, pstFrame->u32Height, pstShape, ai32Clip))
  {
    return DM_SUCCESS;
  }
  for (i32Dy = ai32Clip[1]; i32Dy < ai32Clip[3]; i32Dy++)
  {
    uint8 *pu8Row = pstFrame->pu8Data + ((size_t)i32Dy * pstFrame->u32Pitch);
    af__cur_blend_row(pu8Row, pstShape, i32Dy - pstShape->i32PosY, ai32Clip[0], ai32Clip[2]);
  }
  return DM_SUCCESS;
}

/* ============================ DXGI 光标状态缓存与 D3D11 区域合成 ============================ */

af_win_cursor_ctx_st *af_win_cursor_create(void)
{
  af_win_cursor_ctx_st *pstC =
      (af_win_cursor_ctx_st *)dm_malloc_tag(sizeof(*pstC), AF_TAG_STREAM);

  if (NULL != pstC)
  {
    memset(pstC, 0, sizeof(*pstC));
  }
  return pstC;
}

void af_win_cursor_destroy(dm_io af_win_cursor_ctx_st *pstC)
{
  if (NULL == pstC)
  {
    return;
  }
  if (NULL != pstC->pStaging)
  {
    ID3D11Texture2D_Release(pstC->pStaging);
    pstC->pStaging = NULL;
  }
  if (NULL != pstC->pu8ShapeBuf)
  {
    dm_free_tag(pstC->pu8ShapeBuf);
    pstC->pu8ShapeBuf = NULL;
  }
  dm_free_tag(pstC);
}

int af_win_cursor_update_dxgi(dm_io af_win_cursor_ctx_st *pstC,
                              dm_io IDXGIOutputDuplication *pDupl,
                              dm_in const DXGI_OUTDUPL_FRAME_INFO *pstFi)
{
  DXGI_OUTDUPL_POINTER_SHAPE_INFO stInfo;
  UINT uReq = 0u;
  HRESULT hr = S_OK;

  if ((NULL == pstC) || (NULL == pDupl) || (NULL == pstFi))
  {
    return DM_INVALID;
  }
  if (0 != pstFi->LastMouseUpdateTime.QuadPart)
  {
    pstC->i32PosX = (int32)pstFi->PointerPosition.Position.x;
    pstC->i32PosY = (int32)pstFi->PointerPosition.Position.y;
    pstC->bVisible = pstFi->PointerPosition.Visible ? DM_TRUE : DM_FALSE;
  }
  if (0u == pstFi->PointerShapeBufferSize)
  {
    return DM_SUCCESS;
  }
  if (pstFi->PointerShapeBufferSize > pstC->u32BufCap)
  {
    uint8 *pu8New = (uint8 *)dm_malloc_tag(pstFi->PointerShapeBufferSize, AF_TAG_STREAM);
    if (NULL == pu8New)
    {
      return DM_ALLOC;
    }
    if (NULL != pstC->pu8ShapeBuf)
    {
      dm_free_tag(pstC->pu8ShapeBuf);
    }
    pstC->pu8ShapeBuf = pu8New;
    pstC->u32BufCap = pstFi->PointerShapeBufferSize;
  }
  memset(&stInfo, 0, sizeof(stInfo));
  hr = IDXGIOutputDuplication_GetFramePointerShape(pDupl, pstFi->PointerShapeBufferSize,
                                                   pstC->pu8ShapeBuf, &uReq, &stInfo);
  if (FAILED(hr))
  {
    return DM_FAILD;
  }
  pstC->u32Type = stInfo.Type;
  pstC->u32Width = stInfo.Width;
  pstC->u32Height = stInfo.Height;
  pstC->u32Pitch = stInfo.Pitch;
  pstC->u32DataLen = uReq;
  return DM_SUCCESS;
}

static bool_t af__cur_ensure_staging(dm_io af_win_cursor_ctx_st *pstC, dm_io ID3D11Device *pDev,
                                     dm_in uint32 u32NeedW, dm_in uint32 u32NeedH)
{
  D3D11_TEXTURE2D_DESC stDesc;
  ID3D11Texture2D *pNew = NULL;
  uint32 u32W = (u32NeedW < 64u) ? 64u : u32NeedW;
  uint32 u32H = (u32NeedH < 64u) ? 64u : u32NeedH;

  if ((NULL != pstC->pStaging) && (pstC->u32StgW >= u32NeedW) && (pstC->u32StgH >= u32NeedH))
  {
    return DM_TRUE;
  }
  memset(&stDesc, 0, sizeof(stDesc));
  stDesc.Width = u32W;
  stDesc.Height = u32H;
  stDesc.MipLevels = 1u;
  stDesc.ArraySize = 1u;
  stDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  stDesc.SampleDesc.Count = 1u;
  stDesc.Usage = D3D11_USAGE_STAGING;
  stDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
  if (FAILED(ID3D11Device_CreateTexture2D(pDev, &stDesc, NULL, &pNew)))
  {
    return DM_FALSE;
  }
  if (NULL != pstC->pStaging)
  {
    ID3D11Texture2D_Release(pstC->pStaging);
  }
  pstC->pStaging = pNew;
  pstC->u32StgW = u32W;
  pstC->u32StgH = u32H;
  return DM_TRUE;
}

void af_win_cursor_draw_d3d(dm_io af_win_cursor_ctx_st *pstC, dm_io ID3D11Device *pDev,
                            dm_io ID3D11DeviceContext *pCtx, dm_io ID3D11Texture2D *pDeskTex)
{
  D3D11_TEXTURE2D_DESC stDeskDesc;
  af_win_cursor_shape_st stShape;
  int32 ai32Clip[4] = {0, 0, 0, 0};
  D3D11_BOX stBox;
  D3D11_MAPPED_SUBRESOURCE stMap;
  af_win_bgra_frame_st stFrame;
  uint32 u32W = 0u;
  uint32 u32H = 0u;

  if ((NULL == pstC) || (NULL == pDev) || (NULL == pCtx) || (NULL == pDeskTex) ||
      (!pstC->bVisible) || (NULL == pstC->pu8ShapeBuf))
  {
    return;
  }
  ID3D11Texture2D_GetDesc(pDeskTex, &stDeskDesc);
  stShape.u32Type = pstC->u32Type;
  stShape.u32Width = pstC->u32Width;
  stShape.u32Height = pstC->u32Height;
  stShape.u32Pitch = pstC->u32Pitch;
  stShape.i32PosX = pstC->i32PosX;
  stShape.i32PosY = pstC->i32PosY;
  stShape.bVisible = pstC->bVisible;
  stShape.pu8Data = pstC->pu8ShapeBuf;
  stShape.u32DataLen = pstC->u32DataLen;

  if (!af__cur_clip_rect(stDeskDesc.Width, stDeskDesc.Height, &stShape, ai32Clip))
  {
    return;
  }
  u32W = (uint32)(ai32Clip[2] - ai32Clip[0]);
  u32H = (uint32)(ai32Clip[3] - ai32Clip[1]);
  if (!af__cur_ensure_staging(pstC, pDev, u32W, u32H))
  {
    return;
  }
  stBox.left = (UINT)ai32Clip[0];
  stBox.top = (UINT)ai32Clip[1];
  stBox.front = 0u;
  stBox.right = (UINT)ai32Clip[2];
  stBox.bottom = (UINT)ai32Clip[3];
  stBox.back = 1u;
  ID3D11DeviceContext_CopySubresourceRegion(pCtx, (ID3D11Resource *)pstC->pStaging, 0u, 0u, 0u, 0u,
                                            (ID3D11Resource *)pDeskTex, 0u, &stBox);
  if (FAILED(ID3D11DeviceContext_Map(pCtx, (ID3D11Resource *)pstC->pStaging, 0u,
                                     D3D11_MAP_READ_WRITE, 0u, &stMap)))
  {
    return;
  }
  stFrame.pu8Data = (uint8 *)stMap.pData;
  stFrame.u32Width = u32W;
  stFrame.u32Height = u32H;
  stFrame.u32Pitch = stMap.RowPitch;
  stShape.i32PosX = pstC->i32PosX - ai32Clip[0];
  stShape.i32PosY = pstC->i32PosY - ai32Clip[1];
  (void)af_win_cursor_blend_bgra(&stFrame, &stShape);
  ID3D11DeviceContext_Unmap(pCtx, (ID3D11Resource *)pstC->pStaging, 0u);

  stBox.left = 0u;
  stBox.top = 0u;
  stBox.right = u32W;
  stBox.bottom = u32H;
  ID3D11DeviceContext_CopySubresourceRegion(pCtx, (ID3D11Resource *)pDeskTex, 0u, (UINT)ai32Clip[0],
                                            (UINT)ai32Clip[1], 0u, (ID3D11Resource *)pstC->pStaging,
                                            0u, &stBox);
}
