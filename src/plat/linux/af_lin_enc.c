/**
 ******************************************************************************
 * @file    af_lin_enc.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Linux 硬件 HEVC 编码器自动探测分派（NVENC -> VA-API）与 4:4:4 探活缓存。
 ******************************************************************************
 */

#define DM_LOG_MOD "lin_enc"

#include "af_lin_int.h"

#include <stdlib.h>
#include <string.h>

static const af_lin_enc_ops_st *g_pstTestEncOps = NULL;
static pthread_mutex_t g_stEncProbeMtx = PTHREAD_MUTEX_INITIALIZER;
static bool_t g_bEncProbeCached = DM_FALSE;
static const af_lin_enc_ops_st *g_pstCachedOps = NULL;
static bool_t g_bCached444 = DM_FALSE;

void af_lin_enc_set_ops_for_test(dm_in const af_lin_enc_ops_st *pstOps)
{
  pthread_mutex_lock(&g_stEncProbeMtx);
  g_pstTestEncOps = pstOps;
  pthread_mutex_unlock(&g_stEncProbeMtx);
}

static uint32 af__lin_enc_build_cands(dm_out const af_lin_enc_ops_st *apCands[2])
{
  const char *pcForce = getenv("AFAR_LIN_ENC");

  if ((NULL != pcForce) && ('\0' != pcForce[0]))
  {
    if (0 == strcmp(pcForce, "nvenc"))
    {
      apCands[0] = af_lin_enc_nvenc_ops();
      return 1u;
    }
    if (0 == strcmp(pcForce, "vaapi"))
    {
      apCands[0] = af_lin_enc_vaapi_ops();
      return 1u;
    }
  }
  apCands[0] = af_lin_enc_nvenc_ops();
  apCands[1] = af_lin_enc_vaapi_ops();
  return 2u;
}

static const af_lin_enc_ops_st *af__lin_enc_probe_live(dm_out bool_t *pbSupport444)
{
  const af_lin_enc_ops_st *apCands[2] = {NULL, NULL};
  uint32 u32Cnt = af__lin_enc_build_cands(apCands);
  uint32 i = 0u;

  for (i = 0u; i < u32Cnt; i++)
  {
    bool_t b444 = DM_FALSE;
    if ((NULL != apCands[i]) && (NULL != apCands[i]->pfProbe) && apCands[i]->pfProbe(&b444))
    {
      if (NULL != pbSupport444)
      {
        *pbSupport444 = b444;
      }
      DM_LOG_INFO("selected hardware HEVC backend=%s hevc444=%d", apCands[i]->pcName, (int)b444);
      return apCands[i];
    }
  }
  return NULL;
}

static const af_lin_enc_ops_st *af__lin_enc_select(dm_out bool_t *pbSupport444)
{
  const af_lin_enc_ops_st *pstTest = NULL;
  const af_lin_enc_ops_st *pstOps = NULL;
  const char *pcForce = getenv("AFAR_LIN_ENC");
  bool_t b444 = DM_FALSE;

  if (NULL != pbSupport444)
  {
    *pbSupport444 = DM_FALSE;
  }
  pthread_mutex_lock(&g_stEncProbeMtx);
  pstTest = g_pstTestEncOps;
  if ((NULL == pstTest) && ((NULL == pcForce) || ('\0' == pcForce[0])) && g_bEncProbeCached)
  {
    pstOps = g_pstCachedOps;
    b444 = g_bCached444;
    pthread_mutex_unlock(&g_stEncProbeMtx);
    if (NULL != pbSupport444)
    {
      *pbSupport444 = b444;
    }
    return pstOps;
  }
  pthread_mutex_unlock(&g_stEncProbeMtx);

  if (NULL != pstTest)
  {
    if ((NULL != pstTest->pfProbe) && pstTest->pfProbe(&b444))
    {
      if (NULL != pbSupport444)
      {
        *pbSupport444 = b444;
      }
      return pstTest;
    }
    return NULL;
  }

  pstOps = af__lin_enc_probe_live(&b444);
  if ((NULL == pcForce) || ('\0' == pcForce[0]))
  {
    pthread_mutex_lock(&g_stEncProbeMtx);
    g_pstCachedOps = pstOps;
    g_bCached444 = b444;
    g_bEncProbeCached = DM_TRUE;
    pthread_mutex_unlock(&g_stEncProbeMtx);
  }
  if (NULL != pbSupport444)
  {
    *pbSupport444 = b444;
  }
  return pstOps;
}

af_lin_enc_backend_et af_lin_enc_probe(dm_out bool_t *pbSupport444)
{
  const af_lin_enc_ops_st *pstOps = af__lin_enc_select(pbSupport444);
  return (NULL != pstOps) ? pstOps->eBackend : AF_LIN_ENC_NONE;
}

bool_t af_plat_hevc444_supported(void)
{
  bool_t b444 = DM_FALSE;
  (void)af_lin_enc_probe(&b444);
  return b444;
}

static int af__lin_enc_open_with(dm_in const af_lin_enc_ops_st *pstOps,
                                 dm_in const af_lin_enc_cfg_st *pstCfg,
                                 dm_out af_lin_enc_st **ppOut, dm_out bool_t *pbEff444)
{
  af_lin_enc_st *pstEnc = NULL;
  void *pvImpl = NULL;
  bool_t b444 = DM_FALSE;
  int iRc = DM_UNSUPPORTED;

  if ((NULL == pstOps) || (NULL == pstOps->pfOpen))
  {
    return DM_UNSUPPORTED;
  }
  iRc = pstOps->pfOpen(pstCfg, &pvImpl, &b444);
  if (DM_SUCCESS != iRc)
  {
    return iRc;
  }
  pstEnc = (af_lin_enc_st *)dm_calloc_tag(1u, sizeof(*pstEnc), AF_TAG_STREAM);
  if (NULL == pstEnc)
  {
    if (NULL != pstOps->pfClose)
    {
      pstOps->pfClose(pvImpl);
    }
    return DM_ALLOC;
  }
  pstEnc->pstOps = pstOps;
  pstEnc->pvImpl = pvImpl;
  pstEnc->bEff444 = b444;
  *ppOut = pstEnc;
  if (NULL != pbEff444)
  {
    *pbEff444 = b444;
  }
  return DM_SUCCESS;
}

int af_lin_enc_open(dm_in const af_lin_enc_cfg_st *pstCfg, dm_out af_lin_enc_st **ppOut,
                    dm_out bool_t *pbEff444)
{
  const af_lin_enc_ops_st *pstOps = NULL;
  const char *pcForce = getenv("AFAR_LIN_ENC");
  int iRc = DM_UNSUPPORTED;

  if ((NULL == pstCfg) || (NULL == ppOut) || (0u == pstCfg->u16EncW) || (0u == pstCfg->u16EncH))
  {
    return DM_INVALID;
  }
  *ppOut = NULL;
  if (NULL != pbEff444)
  {
    *pbEff444 = DM_FALSE;
  }
  pstOps = af__lin_enc_select(NULL);
  iRc = af__lin_enc_open_with(pstOps, pstCfg, ppOut, pbEff444);
  if ((DM_SUCCESS != iRc) && (NULL == g_pstTestEncOps) &&
      ((NULL == pcForce) || ('\0' == pcForce[0])) && (pstOps == af_lin_enc_nvenc_ops()))
  {
    DM_LOG_WARN("nvenc open failed rc=%d, falling back to vaapi", iRc);
    iRc = af__lin_enc_open_with(af_lin_enc_vaapi_ops(), pstCfg, ppOut, pbEff444);
  }
  return iRc;
}

int af_lin_enc_encode(dm_io af_lin_enc_st *pstEnc, dm_in const af_lin_cap_frame_st *pstFrame,
                      dm_in bool_t bForceIdr, dm_out af_lin_enc_pkt_st *pstOut)
{
  if ((NULL == pstEnc) || (NULL == pstEnc->pstOps) || (NULL == pstEnc->pstOps->pfEncode) ||
      (NULL == pstFrame) || (NULL == pstOut))
  {
    return DM_INVALID;
  }
  return pstEnc->pstOps->pfEncode(pstEnc->pvImpl, pstFrame, bForceIdr, pstOut);
}

int af_lin_enc_set_bitrate(dm_io af_lin_enc_st *pstEnc, dm_in uint32 u32AvgBps)
{
  if ((NULL == pstEnc) || (NULL == pstEnc->pstOps) || (NULL == pstEnc->pstOps->pfSetBitrate) ||
      (0u == u32AvgBps))
  {
    return DM_INVALID;
  }
  return pstEnc->pstOps->pfSetBitrate(pstEnc->pvImpl, u32AvgBps);
}

void af_lin_enc_close(dm_io af_lin_enc_st *pstEnc)
{
  if (NULL == pstEnc)
  {
    return;
  }
  if ((NULL != pstEnc->pstOps) && (NULL != pstEnc->pstOps->pfClose))
  {
    pstEnc->pstOps->pfClose(pstEnc->pvImpl);
  }
  dm_free_tag(pstEnc);
}

/* ============================ 公共 BT.709 色彩空间转换（NV12 / YUV444） ============================ */

static uint8 af__lin_clamp8(dm_in int32 i32V)
{
  if (i32V < 0) { return 0u; }
  if (i32V > 255) { return 255u; }
  return (uint8)i32V;
}

static void af__lin_rgb_to_yuv709(dm_in const uint8 *pu8Px, dm_in af_lin_pix_fmt_et eFmt,
                                  dm_out uint8 *pu8Y, dm_out uint8 *pu8U, dm_out uint8 *pu8V)
{
  bool_t bRgb = ((AF_LIN_PIX_RGBX == eFmt) || (AF_LIN_PIX_RGBA == eFmt)) ? DM_TRUE : DM_FALSE;
  int32 i32R = bRgb ? (int32)pu8Px[0] : (int32)pu8Px[2];
  int32 i32G = (int32)pu8Px[1];
  int32 i32B = bRgb ? (int32)pu8Px[2] : (int32)pu8Px[0];

  *pu8Y = af__lin_clamp8(((47 * i32R + 157 * i32G + 16 * i32B + 128) >> 8) + 16);
  *pu8U = af__lin_clamp8(((-26 * i32R - 86 * i32G + 112 * i32B + 128) >> 8) + 128);
  *pu8V = af__lin_clamp8(((112 * i32R - 102 * i32G - 10 * i32B + 128) >> 8) + 128);
}

static int af__lin_validate_conv_src(dm_in const af_lin_cap_frame_st *pstFrm, dm_in uint16 u16W,
                                     dm_in uint16 u16H, dm_in const uint8 *pu8Dst)
{
  size_t uMinStride = 0u;

  if ((NULL == pstFrm) || (NULL == pstFrm->pu8Data) || (NULL == pu8Dst) || (0u == pstFrm->u32W) ||
      (0u == pstFrm->u32H) || (0u == u16W) || (0u == u16H))
  {
    return DM_INVALID;
  }
  uMinStride = (AF_LIN_PIX_NV12 == pstFrm->eFmt) ? (size_t)pstFrm->u32W : ((size_t)pstFrm->u32W * 4u);
  if ((size_t)pstFrm->u32Stride < uMinStride) { return DM_INVALID; }
  return DM_SUCCESS;
}

int af_lin_enc_frame_to_nv12(dm_in const af_lin_cap_frame_st *pstFrm, dm_in uint16 u16W,
                             dm_in uint16 u16H, dm_out uint8 *pu8Dst)
{
  uint8 *pu8Y = NULL;
  uint8 *pu8Uv = NULL;
  uint32 y = 0u;
  uint32 x = 0u;

  if ((DM_SUCCESS != af__lin_validate_conv_src(pstFrm, u16W, u16H, pu8Dst)) ||
      (0u != (u16W & 1u)) || (0u != (u16H & 1u)))
  {
    return DM_INVALID;
  }
  pu8Y = pu8Dst;
  pu8Uv = pu8Dst + ((size_t)u16W * (size_t)u16H);
  if (AF_LIN_PIX_NV12 == pstFrm->eFmt)
  {
    uint32 u32CopyW = (pstFrm->u32W < u16W) ? pstFrm->u32W : (uint32)u16W;
    uint32 u32CopyH = (pstFrm->u32H < u16H) ? pstFrm->u32H : (uint32)u16H;
    memset(pu8Y, 16, (size_t)u16W * (size_t)u16H);
    memset(pu8Uv, 128, (size_t)u16W * (size_t)(u16H / 2u));
    for (y = 0u; y < u32CopyH; y++)
    {
      memcpy(pu8Y + ((size_t)y * u16W), pstFrm->pu8Data + ((size_t)y * pstFrm->u32Stride), u32CopyW);
    }
    for (y = 0u; y < (u32CopyH / 2u); y++)
    {
      const uint8 *pu8SrcUv = pstFrm->pu8Data + ((size_t)(pstFrm->u32H + y) * pstFrm->u32Stride);
      memcpy(pu8Uv + ((size_t)y * u16W), pu8SrcUv, u32CopyW);
    }
    return DM_SUCCESS;
  }
  for (y = 0u; y < u16H; y++)
  {
    uint32 u32Sy = (y * pstFrm->u32H) / (uint32)u16H;
    const uint8 *pu8Row = pstFrm->pu8Data + ((size_t)u32Sy * pstFrm->u32Stride);
    uint8 *pu8DstY = pu8Y + ((size_t)y * u16W);
    uint8 *pu8DstUv = pu8Uv + ((size_t)(y >> 1) * u16W);
    for (x = 0u; x < u16W; x++)
    {
      uint32 u32Sx = (x * pstFrm->u32W) / (uint32)u16W;
      uint8 u8Y = 16u;
      uint8 u8U = 128u;
      uint8 u8V = 128u;
      af__lin_rgb_to_yuv709(pu8Row + ((size_t)u32Sx * 4u), pstFrm->eFmt, &u8Y, &u8U, &u8V);
      pu8DstY[x] = u8Y;
      if ((0u == (y & 1u)) && (0u == (x & 1u)))
      {
        pu8DstUv[x] = u8U;
        pu8DstUv[x + 1u] = u8V;
      }
    }
  }
  return DM_SUCCESS;
}

int af_lin_enc_frame_to_yuv444(dm_in const af_lin_cap_frame_st *pstFrm, dm_in uint16 u16W,
                               dm_in uint16 u16H, dm_out uint8 *pu8Dst)
{
  size_t uPlane = (size_t)u16W * (size_t)u16H;
  uint8 *pu8Y = NULL;
  uint8 *pu8U = NULL;
  uint8 *pu8V = NULL;
  uint32 y = 0u;
  uint32 x = 0u;

  if ((DM_SUCCESS != af__lin_validate_conv_src(pstFrm, u16W, u16H, pu8Dst)) ||
      (AF_LIN_PIX_NV12 == pstFrm->eFmt))
  {
    return DM_INVALID;
  }
  pu8Y = pu8Dst;
  pu8U = pu8Dst + uPlane;
  pu8V = pu8Dst + (uPlane * 2u);
  for (y = 0u; y < u16H; y++)
  {
    uint32 u32Sy = (y * pstFrm->u32H) / (uint32)u16H;
    const uint8 *pu8Row = pstFrm->pu8Data + ((size_t)u32Sy * pstFrm->u32Stride);
    for (x = 0u; x < u16W; x++)
    {
      uint32 u32Sx = (x * pstFrm->u32W) / (uint32)u16W;
      size_t uIdx = ((size_t)y * u16W) + x;
      af__lin_rgb_to_yuv709(pu8Row + ((size_t)u32Sx * 4u), pstFrm->eFmt, &pu8Y[uIdx], &pu8U[uIdx],
                            &pu8V[uIdx]);
    }
  }
  return DM_SUCCESS;
}
