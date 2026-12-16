/**
 ******************************************************************************
 * @file    af_win_hevc_nalu.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Windows HEVC Annex-B→HVCC 转换器与 RBSP SPS 4:4:4 位流解析器（AF-020）。
 ******************************************************************************
 */

#define DM_LOG_MOD "win_hevc_nalu"

#include "af_win_int.h"
#include "af_direct_proto.h"
#include "af_modules.h"

#include <d3d11.h>
#include <dxgi1_2.h>
#include <mfapi.h>

#include <string.h>

#define AF_WIN_HEVC_RBSP_MAX  256u
#define AF_WIN_HEVC_MAX_SUB   6u

typedef struct af__hevc_hvcc_res
{
  uint8 *pu8Hvcc;
  uint32 u32HvccLen;
  bool_t bIsIdr;
} af__hevc_hvcc_res_st;

typedef struct af__hevc_br
{
  const uint8 *pu8Buf;
  uint32 u32Bytes;
  uint32 u32BitPos;
} af__hevc_br_st;

/* ============================ Annex-B 起始码扫描与参数集提取 ============================ */

static bool_t af__hevc_find_sc(dm_in const uint8 *pu8Buf, dm_in size_t uLen, dm_in size_t uFrom,
                               dm_out size_t *puPos, dm_out size_t *puScLen)
{
  size_t i = uFrom;

  while ((i + 2u) < uLen)
  {
    if ((0u == pu8Buf[i]) && (0u == pu8Buf[i + 1u]))
    {
      if (((i + 3u) < uLen) && (0u == pu8Buf[i + 2u]) && (1u == pu8Buf[i + 3u]))
      {
        *puPos = i;
        *puScLen = 4u;
        return DM_TRUE;
      }
      if (1u == pu8Buf[i + 2u])
      {
        *puPos = i;
        *puScLen = 3u;
        return DM_TRUE;
      }
    }
    i++;
  }
  return DM_FALSE;
}

static bool_t af__hevc_next_nalu(dm_in const uint8 *pu8Buf, dm_in size_t uLen, dm_io size_t *puCur,
                                 dm_out const uint8 **ppu8Nalu, dm_out size_t *puNaluLen)
{
  size_t uScPos = 0u, uScLen = 0u, uStart = 0u, uNext = uLen, uNextSc = 0u;

  if ((*puCur >= uLen) || (!af__hevc_find_sc(pu8Buf, uLen, *puCur, &uScPos, &uScLen)))
  {
    return DM_FALSE;
  }
  uStart = uScPos + uScLen;
  if (af__hevc_find_sc(pu8Buf, uLen, uStart, &uNext, &uNextSc))
  {
    *puCur = uNext;
  }
  else
  {
    uNext = uLen;
    *puCur = uLen;
  }
  *ppu8Nalu = pu8Buf + uStart;
  *puNaluLen = (uNext > uStart) ? (uNext - uStart) : 0u;
  return DM_TRUE;
}

static void af__hevc_store_ps(dm_io af_win_hevc_ps_cache_st *pstPs, dm_in uint8 u8Type,
                              dm_in const uint8 *pu8Nalu, dm_in size_t uLen)
{
  if ((NULL == pstPs) || (uLen < 2u) || (uLen > AF_WIN_HEVC_PS_MAX))
  {
    return;
  }
  if (32u == u8Type)
  {
    memcpy(pstPs->au8Vps, pu8Nalu, uLen);
    pstPs->u16VpsLen = (uint16)uLen;
  }
  else if (33u == u8Type)
  {
    memcpy(pstPs->au8Sps, pu8Nalu, uLen);
    pstPs->u16SpsLen = (uint16)uLen;
  }
  else if (34u == u8Type)
  {
    memcpy(pstPs->au8Pps, pu8Nalu, uLen);
    pstPs->u16PpsLen = (uint16)uLen;
  }
}

int af_win_hevc_ps_feed_annexb(dm_io af_win_hevc_ps_cache_st *pstPs, dm_in const uint8 *pu8Data,
                               dm_in size_t uLen)
{
  size_t uCur = 0u, uNlen = 0u;
  const uint8 *pu8Nalu = NULL;
  uint32 u32Found = 0u;

  if ((NULL == pstPs) || (NULL == pu8Data) || (uLen < 5u))
  {
    return DM_INVALID;
  }
  while (af__hevc_next_nalu(pu8Data, uLen, &uCur, &pu8Nalu, &uNlen))
  {
    if (uNlen >= 2u)
    {
      uint8 u8T = (uint8)((pu8Nalu[0] >> 1) & 0x3Fu);
      if ((32u == u8T) || (33u == u8T) || (34u == u8T))
      {
        af__hevc_store_ps(pstPs, u8T, pu8Nalu, uNlen);
        u32Found++;
      }
    }
  }
  return (u32Found > 0u) ? DM_SUCCESS : DM_NOT_FOUND;
}

static int af__hevc_pack_config(dm_in const af_win_hevc_ps_cache_st *pstPs,
                                dm_in const af_win_hevc_conv_in_st *pstIn,
                                dm_out af_win_hevc_conv_out_st *pstOut)
{
  size_t uNeed = 0u, uOut = 0u;
  uint8 *pu8Cfg = NULL;
  af_dp_vid_config_t stCfg = {pstIn->u16EncW, pstIn->u16EncH, pstPs->au8Vps, pstPs->u16VpsLen,
                              pstPs->au8Sps, pstPs->u16SpsLen, pstPs->au8Pps, pstPs->u16PpsLen};

  if ((0u == pstPs->u16VpsLen) || (0u == pstPs->u16SpsLen) || (0u == pstPs->u16PpsLen))
  {
    return DM_NOT_FOUND;
  }
  uNeed = 10u + (size_t)pstPs->u16VpsLen + (size_t)pstPs->u16SpsLen + (size_t)pstPs->u16PpsLen;
  pu8Cfg = (uint8 *)dm_malloc_tag(uNeed, AF_TAG_STREAM_FRAME);
  if (NULL == pu8Cfg)
  {
    return DM_ALLOC;
  }
  if (AF_DP_OK != af_dp_vid_config_encode(&stCfg, pu8Cfg, uNeed, &uOut))
  {
    dm_free_tag(pu8Cfg);
    return DM_FAILD;
  }
  pstOut->pu8Config = pu8Cfg;
  pstOut->u32ConfigLen = (uint32)uOut;
  pstOut->u32ConfigFlags = AF_VFLAG_CONFIG | (pstIn->bChroma444 ? AF_VFLAG_CHROMA_444 : 0u);
  return DM_SUCCESS;
}

static int af__hevc_pack_hvcc_core(dm_in const uint8 *pu8In, dm_in size_t uInLen,
                                   dm_io af_win_hevc_ps_cache_st *pstPs,
                                   dm_out af__hevc_hvcc_res_st *pstRes)
{
  size_t uCur = 0u, uCap = 0u, uWpos = 0u, uNlen = 0u;
  const uint8 *pu8Nalu = NULL;
  uint8 *pu8Hvcc = NULL;
  bool_t bIdr = DM_FALSE;

  memset(pstRes, 0, sizeof(*pstRes));
  if ((NULL == pu8In) || (uInLen < 5u))
  {
    return DM_INVALID;
  }
  uCap = uInLen + (uInLen / 3u) + 16u;
  pu8Hvcc = (uint8 *)dm_malloc_tag(uCap, AF_TAG_STREAM_FRAME);
  if (NULL == pu8Hvcc)
  {
    return DM_ALLOC;
  }
  while (af__hevc_next_nalu(pu8In, uInLen, &uCur, &pu8Nalu, &uNlen))
  {
    uint8 u8T = 0u;
    if (uNlen < 2u)
    {
      dm_free_tag(pu8Hvcc);
      return DM_INVALID;
    }
    u8T = (uint8)((pu8Nalu[0] >> 1) & 0x3Fu);
    if ((32u == u8T) || (33u == u8T) || (34u == u8T))
    {
      af__hevc_store_ps(pstPs, u8T, pu8Nalu, uNlen);
      continue;
    }
    if (35u == u8T)
    {
      continue;
    }
    if ((19u == u8T) || (20u == u8T) || (21u == u8T))
    {
      bIdr = DM_TRUE;
    }
    if ((uWpos + 4u + uNlen) > uCap)
    {
      dm_free_tag(pu8Hvcc);
      return AF_ERR_TOO_BIG;
    }
    pu8Hvcc[uWpos] = (uint8)((uNlen >> 24) & 0xFFu);
    pu8Hvcc[uWpos + 1u] = (uint8)((uNlen >> 16) & 0xFFu);
    pu8Hvcc[uWpos + 2u] = (uint8)((uNlen >> 8) & 0xFFu);
    pu8Hvcc[uWpos + 3u] = (uint8)(uNlen & 0xFFu);
    memcpy(pu8Hvcc + uWpos + 4u, pu8Nalu, uNlen);
    uWpos += 4u + uNlen;
  }
  if ((0u == uWpos) || (AF_DP_OK != af_dp_hvcc_validate(pu8Hvcc, uWpos)))
  {
    dm_free_tag(pu8Hvcc);
    return DM_INVALID;
  }
  pstRes->pu8Hvcc = pu8Hvcc;
  pstRes->u32HvccLen = (uint32)uWpos;
  pstRes->bIsIdr = bIdr;
  return DM_SUCCESS;
}

int af_win_hevc_convert_annexb(dm_io af_win_hevc_ps_cache_st *pstPs,
                               dm_in const af_win_hevc_conv_in_st *pstIn,
                               dm_out af_win_hevc_conv_out_st *pstOut)
{
  af__hevc_hvcc_res_st stRes;
  bool_t bKey = DM_FALSE;
  int iRc = DM_SUCCESS;

  if ((NULL == pstPs) || (NULL == pstIn) || (NULL == pstOut))
  {
    return DM_INVALID;
  }
  memset(pstOut, 0, sizeof(*pstOut));
  iRc = af__hevc_pack_hvcc_core(pstIn->pu8AnnexB, pstIn->uLen, pstPs, &stRes);
  if (DM_SUCCESS != iRc)
  {
    return iRc;
  }
  bKey = (pstIn->bCleanPoint || stRes.bIsIdr) ? DM_TRUE : DM_FALSE;
  if (bKey)
  {
    iRc = af__hevc_pack_config(pstPs, pstIn, pstOut);
    if (DM_SUCCESS != iRc)
    {
      dm_free_tag(stRes.pu8Hvcc);
      return iRc;
    }
  }
  pstOut->pu8Hvcc = stRes.pu8Hvcc;
  pstOut->u32HvccLen = stRes.u32HvccLen;
  pstOut->bIsKey = bKey;
  pstOut->u32FrameFlags = (bKey ? AF_VFLAG_KEYFRAME : 0u) | pstIn->u32ExtraFlags |
                          (pstIn->bChroma444 ? AF_VFLAG_CHROMA_444 : 0u);
  return DM_SUCCESS;
}

/* ============================ HEVC SPS RBSP 解析 (chroma_format_idc == 3) ============================ */

static bool_t af__hevc_br_read_bits(dm_io af__hevc_br_st *pstBr, dm_in uint32 u32N,
                                    dm_out uint32 *pu32Val)
{
  uint32 u32Total = pstBr->u32Bytes * 8u;
  uint32 u32Acc = 0u;
  uint32 i = 0u;

  if ((u32N > 32u) || (pstBr->u32BitPos > u32Total) || (u32N > (u32Total - pstBr->u32BitPos)))
  {
    return DM_FALSE;
  }
  for (i = 0u; i < u32N; i++)
  {
    uint32 u32Byte = pstBr->u32BitPos >> 3;
    uint32 u32Shift = 7u - (pstBr->u32BitPos & 7u);
    u32Acc = (u32Acc << 1) | ((uint32)(pstBr->pu8Buf[u32Byte] >> u32Shift) & 1u);
    pstBr->u32BitPos++;
  }
  *pu32Val = u32Acc;
  return DM_TRUE;
}

static bool_t af__hevc_br_skip_bits(dm_io af__hevc_br_st *pstBr, dm_in uint32 u32N)
{
  uint32 u32Total = pstBr->u32Bytes * 8u;

  if ((pstBr->u32BitPos > u32Total) || (u32N > (u32Total - pstBr->u32BitPos)))
  {
    return DM_FALSE;
  }
  pstBr->u32BitPos += u32N;
  return DM_TRUE;
}

static bool_t af__hevc_br_read_ue(dm_io af__hevc_br_st *pstBr, dm_out uint32 *pu32Val)
{
  uint32 u32Zeros = 0u;
  uint32 u32Bit = 0u;
  uint32 u32Suf = 0u;

  while (DM_TRUE)
  {
    if (!af__hevc_br_read_bits(pstBr, 1u, &u32Bit))
    {
      return DM_FALSE;
    }
    if (0u != u32Bit)
    {
      break;
    }
    if (++u32Zeros >= 31u)
    {
      return DM_FALSE;
    }
  }
  if (0u == u32Zeros)
  {
    *pu32Val = 0u;
    return DM_TRUE;
  }
  if (!af__hevc_br_read_bits(pstBr, u32Zeros, &u32Suf))
  {
    return DM_FALSE;
  }
  *pu32Val = ((1u << u32Zeros) - 1u) + u32Suf;
  return DM_TRUE;
}

static size_t af__hevc_strip_epb(dm_in const uint8 *pu8Src, dm_in size_t uSrcLen,
                                 dm_out uint8 *pu8Dst, dm_in size_t uDstCap)
{
  size_t i = 0u;
  size_t uOut = 0u;
  uint32 u32Zeros = 0u;

  for (i = 0u; (i < uSrcLen) && (uOut < uDstCap); i++)
  {
    uint8 u8B = pu8Src[i];
    if ((u32Zeros >= 2u) && (0x03u == u8B))
    {
      u32Zeros = 0u;
      continue;
    }
    pu8Dst[uOut++] = u8B;
    u32Zeros = (0x00u == u8B) ? (u32Zeros + 1u) : 0u;
  }
  return uOut;
}

static bool_t af__hevc_skip_ptl(dm_io af__hevc_br_st *pstBr, dm_in uint32 u32MaxSub)
{
  uint8 au8Prof[AF_WIN_HEVC_MAX_SUB];
  uint8 au8Lvl[AF_WIN_HEVC_MAX_SUB];
  uint32 i = 0u;

  /* general_profile_space..general_reserved_zero_44bits (88b) + general_level_idc (8b) = 96b */
  if (!af__hevc_br_skip_bits(pstBr, 96u))
  {
    return DM_FALSE;
  }
  for (i = 0u; i < u32MaxSub; i++)
  {
    uint32 u32P = 0u, u32L = 0u;
    if ((!af__hevc_br_read_bits(pstBr, 1u, &u32P)) || (!af__hevc_br_read_bits(pstBr, 1u, &u32L)))
    {
      return DM_FALSE;
    }
    au8Prof[i] = (uint8)u32P;
    au8Lvl[i] = (uint8)u32L;
  }
  if ((u32MaxSub > 0u) && (!af__hevc_br_skip_bits(pstBr, (8u - u32MaxSub) * 2u)))
  {
    return DM_FALSE;
  }
  for (i = 0u; i < u32MaxSub; i++)
  {
    if ((0u != au8Prof[i]) && (!af__hevc_br_skip_bits(pstBr, 88u)))
    {
      return DM_FALSE;
    }
    if ((0u != au8Lvl[i]) && (!af__hevc_br_skip_bits(pstBr, 8u)))
    {
      return DM_FALSE;
    }
  }
  return DM_TRUE;
}

static bool_t af__hevc_sps_nalu_is_444(dm_in const uint8 *pu8Nalu, dm_in size_t uNaluLen)
{
  uint8 au8Rbsp[AF_WIN_HEVC_RBSP_MAX];
  af__hevc_br_st stBr;
  uint32 u32MaxSub = 0u;
  uint32 u32SpsId = 0u;
  uint32 u32Chroma = 0u;
  size_t uRbspLen = 0u;

  if (uNaluLen <= 2u)
  {
    return DM_FALSE;
  }
  uRbspLen = af__hevc_strip_epb(pu8Nalu + 2u, uNaluLen - 2u, au8Rbsp, sizeof(au8Rbsp));
  stBr.pu8Buf = au8Rbsp;
  stBr.u32Bytes = (uint32)uRbspLen;
  stBr.u32BitPos = 0u;
  if ((!af__hevc_br_skip_bits(&stBr, 4u)) || (!af__hevc_br_read_bits(&stBr, 3u, &u32MaxSub)) ||
      (u32MaxSub > AF_WIN_HEVC_MAX_SUB) || (!af__hevc_br_skip_bits(&stBr, 1u)))
  {
    return DM_FALSE;
  }
  if ((!af__hevc_skip_ptl(&stBr, u32MaxSub)) || (!af__hevc_br_read_ue(&stBr, &u32SpsId)) ||
      (u32SpsId > 15u) || (!af__hevc_br_read_ue(&stBr, &u32Chroma)))
  {
    return DM_FALSE;
  }
  return (3u == u32Chroma) ? DM_TRUE : DM_FALSE;
}

bool_t af_win_hevc_sps_is_444(dm_in const uint8 *pu8AnnexB, dm_in uint32 u32Len)
{
  size_t uCur = 0u;
  size_t uNlen = 0u;
  const uint8 *pu8Nalu = NULL;

  if ((NULL == pu8AnnexB) || (u32Len < 6u))
  {
    return DM_FALSE;
  }
  while (af__hevc_next_nalu(pu8AnnexB, (size_t)u32Len, &uCur, &pu8Nalu, &uNlen))
  {
    if ((uNlen > 2u) && (33u == ((pu8Nalu[0] >> 1) & 0x3Fu)))
    {
      return af__hevc_sps_nalu_is_444(pu8Nalu, uNlen);
    }
  }
  return DM_FALSE;
}

/* ============================ 真实 GPU HEVC 4:4:4 实证探活 (AF-020) ============================ */

typedef struct af__probe444_res
{
  bool_t bGotConfig;
  bool_t bSpsIs444;
} af__probe444_res_st;

static INIT_ONCE g_stAf444Once = INIT_ONCE_STATIC_INIT;
static bool_t g_bAf444Sup = DM_FALSE;

static void af__probe_rel(dm_io void **ppObj)
{
  if ((NULL != ppObj) && (NULL != *ppObj))
  {
    IUnknown_Release((IUnknown *)(*ppObj));
    *ppObj = NULL;
  }
}

static void af__probe_on_frame(dm_in const af_plat_vid_frame_st *pstF, dm_io void *pvUser)
{
  af__probe444_res_st *pstR = (af__probe444_res_st *)pvUser;

  if ((NULL != pstR) && (NULL != pstF) && (NULL != pstF->pu8Data) &&
      (0u != (pstF->u32Flags & AF_VFLAG_CONFIG)))
  {
    af_dp_vid_config_t stDec;
    if ((AF_DP_OK == af_dp_vid_config_decode(&stDec, pstF->pu8Data, pstF->u32Len)) &&
        (NULL != stDec.sps) && (stDec.sps_len > 2u) && (stDec.sps_len <= AF_WIN_HEVC_PS_MAX))
    {
      uint8 au8Sps[4u + AF_WIN_HEVC_PS_MAX];
      au8Sps[0] = 0u;
      au8Sps[1] = 0u;
      au8Sps[2] = 0u;
      au8Sps[3] = 1u;
      memcpy(au8Sps + 4u, stDec.sps, stDec.sps_len);
      pstR->bGotConfig = DM_TRUE;
      pstR->bSpsIs444 = af_win_hevc_sps_is_444(au8Sps, 4u + (uint32)stDec.sps_len);
    }
  }
  if ((NULL != pstF) && (NULL != pstF->pu8Data))
  {
    dm_free_tag(pstF->pu8Data);
  }
}

static bool_t af__probe_open_adapter(dm_out IDXGIAdapter1 **ppAdp, dm_out LUID *pstLuid)
{
  IDXGIFactory1 *pFac = NULL;
  IDXGIAdapter1 *pFirst = NULL;
  HMONITOR hMon = NULL;
  WCHAR awcDev[CCHDEVICENAME];
  RECT stRect;
  LUID stWant = {0, 0};
  UINT uIdx = 0u;

  *ppAdp = NULL;
  memset(pstLuid, 0, sizeof(*pstLuid));
  (void)af_win_disp_resolve(0u, &hMon, awcDev, &stWant, &stRect);
  if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&pFac)) || (NULL == pFac))
  {
    return DM_FALSE;
  }
  for (uIdx = 0u; SUCCEEDED(IDXGIFactory1_EnumAdapters1(pFac, uIdx, ppAdp)) && (NULL != *ppAdp);
       uIdx++)
  {
    DXGI_ADAPTER_DESC1 stD;
    memset(&stD, 0, sizeof(stD));
    (void)IDXGIAdapter1_GetDesc1(*ppAdp, &stD);
    if ((0u == uIdx) && (NULL == pFirst)) { pFirst = *ppAdp; IDXGIAdapter1_AddRef(pFirst); }
    if (((0u != stWant.LowPart) || (0 != stWant.HighPart)) &&
        (stD.AdapterLuid.LowPart == stWant.LowPart) &&
        (stD.AdapterLuid.HighPart == stWant.HighPart))
    {
      *pstLuid = stD.AdapterLuid;
      af__probe_rel((void **)&pFirst);
      IDXGIFactory1_Release(pFac);
      return DM_TRUE;
    }
    af__probe_rel((void **)ppAdp);
  }
  IDXGIFactory1_Release(pFac);
  if (NULL != pFirst)
  {
    DXGI_ADAPTER_DESC1 stD;
    memset(&stD, 0, sizeof(stD));
    (void)IDXGIAdapter1_GetDesc1(pFirst, &stD);
    *pstLuid = stD.AdapterLuid;
    *ppAdp = pFirst;
    return DM_TRUE;
  }
  return DM_FALSE;
}

static bool_t af__probe_vp_ayuv(dm_io ID3D11Device *pDev)
{
  ID3D11VideoDevice *pVDev = NULL;
  ID3D11VideoProcessorEnumerator *pEnum = NULL;
  D3D11_VIDEO_PROCESSOR_CONTENT_DESC stCd = {
      .InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE,
      .InputFrameRate = {60u, 1u}, .InputWidth = 256u, .InputHeight = 256u,
      .OutputFrameRate = {60u, 1u}, .OutputWidth = 256u, .OutputHeight = 256u,
      .Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED,
  };
  UINT uSup = 0u;
  bool_t bOk = DM_FALSE;

  if (SUCCEEDED(ID3D11Device_QueryInterface(pDev, &IID_ID3D11VideoDevice, (void **)&pVDev)) &&
      (NULL != pVDev))
  {
    if (SUCCEEDED(ID3D11VideoDevice_CreateVideoProcessorEnumerator(pVDev, &stCd, &pEnum)) &&
        (NULL != pEnum))
    {
      if (SUCCEEDED(ID3D11VideoProcessorEnumerator_CheckVideoProcessorFormat(
              pEnum, DXGI_FORMAT_AYUV, &uSup)) &&
          (0u != (uSup & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT)))
      {
        bOk = DM_TRUE;
      }
      ID3D11VideoProcessorEnumerator_Release(pEnum);
    }
    ID3D11VideoDevice_Release(pVDev);
  }
  return bOk;
}

static bool_t af__probe_verify_sps_444(dm_io ID3D11Device *pDev, dm_io af_win_mf_enc_st *pstEnc,
                                       dm_in bool_t bUseCs)
{
  D3D11_TEXTURE2D_DESC stTd;
  ID3D11Texture2D *pTex = NULL;
  HANDLE hInEv = af_win_mf_in_event(pstEnc);
  HANDLE hOutEv = af_win_mf_out_event(pstEnc);
  uint64 u64EndUs = (dm_hrtime() / 1000ULL) + 300000ULL;
  af__probe444_res_st stRes = {DM_FALSE, DM_FALSE};
  uint32 u32Sub = 0u;

  memset(&stTd, 0, sizeof(stTd));
  stTd.Width = 256u; stTd.Height = 256u; stTd.MipLevels = 1u; stTd.ArraySize = 1u;
  stTd.Format = DXGI_FORMAT_AYUV; stTd.SampleDesc.Count = 1u;
  stTd.Usage = D3D11_USAGE_DEFAULT;
  stTd.BindFlags = bUseCs ? D3D11_BIND_UNORDERED_ACCESS : D3D11_BIND_RENDER_TARGET;
  if (FAILED(ID3D11Device_CreateTexture2D(pDev, &stTd, NULL, &pTex)) || (NULL == pTex))
  {
    return DM_FALSE;
  }
  while ((!stRes.bGotConfig) && ((dm_hrtime() / 1000ULL) < u64EndUs))
  {
    if (u32Sub < 2u)
    {
      int iRc = af_win_mf_submit(pstEnc, pTex, dm_hrtime() / 1000ULL, DM_TRUE, 0u);
      if (DM_SUCCESS == iRc) { u32Sub++; }
      else if ((DM_BUSY == iRc) && (NULL != hInEv)) { (void)WaitForSingleObject(hInEv, 15u); }
    }
    (void)af_win_mf_drain(pstEnc, af__probe_on_frame, 1u, &stRes);
    if (stRes.bGotConfig) { break; }
    if (NULL != hOutEv) { (void)WaitForSingleObject(hOutEv, 15u); }
    else { Sleep(5u); }
  }
  ID3D11Texture2D_Release(pTex);
  return (stRes.bGotConfig && stRes.bSpsIs444) ? DM_TRUE : DM_FALSE;
}

static BOOL CALLBACK af__mf_probe_444_cb(PINIT_ONCE pOnce, PVOID pvParam, PVOID *ppvCtx)
{
  HRESULT hrCo = CoInitializeEx(NULL, COINIT_MULTITHREADED);
  HRESULT hrMf = MFStartup(MF_VERSION, MFSTARTUP_LITE);
  IDXGIAdapter1 *pAdp = NULL;
  ID3D11Device *pDev = NULL;
  ID3D11DeviceContext *pCtx = NULL;
  D3D_FEATURE_LEVEL eLvl = D3D_FEATURE_LEVEL_11_0;
  LUID stLuid = {0, 0};
  af_win_mf_enc_st *pstEnc = NULL;
  bool_t bEff = DM_FALSE;

  (void)pOnce; (void)pvParam; (void)ppvCtx;
  (void)af__probe_open_adapter(&pAdp, &stLuid);
  if (SUCCEEDED(hrMf) &&
      SUCCEEDED(D3D11CreateDevice((IDXGIAdapter *)pAdp,
                                  (NULL != pAdp) ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
                                  NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                                  NULL, 0u, D3D11_SDK_VERSION, &pDev, &eLvl, &pCtx)))
  {
    ID3D10Multithread *pMt = NULL;
    bool_t bVpAyuv = DM_FALSE;
    bool_t bCsAyuv = DM_FALSE;
    if (SUCCEEDED(ID3D11Device_QueryInterface(pDev, &IID_ID3D10Multithread, (void **)&pMt)) &&
        (NULL != pMt))
    {
      (void)ID3D10Multithread_SetMultithreadProtected(pMt, TRUE);
      ID3D10Multithread_Release(pMt);
    }
    bVpAyuv = af__probe_vp_ayuv(pDev);
    bCsAyuv = bVpAyuv ? DM_FALSE : af_win_ayuv_supported(pDev);
    if (bVpAyuv || bCsAyuv)
    {
      af_win_mf_cfg_st stCfg = {pDev, stLuid, 256u, 256u, 60u, DM_TRUE, DM_FALSE, 10000000u, 24000000u};
      if ((DM_SUCCESS == af_win_mf_open(&stCfg, &pstEnc, &bEff)) && bEff)
      {
        g_bAf444Sup = af__probe_verify_sps_444(pDev, pstEnc, bCsAyuv);
      }
      if (NULL != pstEnc) { af_win_mf_close(pstEnc); }
    }
  }
  af__probe_rel((void **)&pCtx);
  af__probe_rel((void **)&pDev);
  af__probe_rel((void **)&pAdp);
  if (SUCCEEDED(hrMf)) { (void)MFShutdown(); }
  if (SUCCEEDED(hrCo)) { CoUninitialize(); }
  return TRUE;
}

bool_t af_plat_hevc444_supported(void)
{
  (void)InitOnceExecuteOnce(&g_stAf444Once, af__mf_probe_444_cb, NULL, NULL);
  return g_bAf444Sup;
}
