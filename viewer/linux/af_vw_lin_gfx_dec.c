/**
 * @file    af_vw_lin_gfx_dec.c
 * @brief   Linux 真实 HEVC 解码管线（dlopen NVDEC 主路 + libavcodec 兜底）、有界 FIFO 队列与编解码探测。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "vw_lin_gfx"

#include "af_vw_lin_internal.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <va/va.h>
#include <va/va_drm.h>

#define AF_VW_VA_MIN           128u
#define AF_VW_VA_MAX           135u
#define AF_VW_CUVID_CODEC_HEVC 8
#define AF_VW_CUVID_CHROMA_420 1
#define AF_VW_CUVID_CHROMA_444 3
#define AF_VW_CUVID_FMT_NV12   0
#define AF_VW_CUVID_PKT_TS     0x02ul
#define AF_VW_CUVID_PKT_EOP    0x08ul
#define AF_VW_CFG_ANNEXB_MAX   4096u
#define AF_VW_DEC_BUF_MAX      (16u * 1024u * 1024u)
#define AF_VW_DEC_Q_CAP        32u

typedef enum af__lin_dec_op {
  AF_DEC_OP_OPEN = 1,
  AF_DEC_OP_RESET = 2,
  AF_DEC_OP_FRAME = 3
} af__lin_dec_op_et;

typedef struct af__lin_dec_job {
  af__lin_dec_op_et eOp;
  uint64 u64Gen;
  uint64 u64CapUs;
  uint32 u32Flags;
  uint32 u32Len;
  uint16 u16W;
  uint16 u16H;
  bool_t bChroma444;
  uint8 *pu8Data;
} af__lin_dec_job_st;

typedef struct af__lin_probe_cache {
  bool_t bValid;
  char acBackend[32];
  bool_t bHevc420;
  bool_t bHevc444;
} af__lin_probe_cache_st;

typedef struct af__sym_ent { size_t uOff; const char *pcName; } af__sym_ent_st;

typedef struct af__lin_dec_state {
  pthread_mutex_t stQMtx;
  pthread_cond_t stQCond;
  pthread_t stDecThr;
  bool_t bQMtxInit;
  bool_t bQCondInit;
  bool_t bDecThrRun;
  bool_t bDecStop;
  bool_t bQDropUntilKey;
  _Atomic uint64 a64ActiveGen;
  af__lin_dec_job_st *apstQ[AF_VW_DEC_Q_CAP];
  uint32 u32QHead;
  uint32 u32QCnt;

  /* 以下解码器与后台缓冲字段仅由独立解码线程 af_vw_lin_dec 访问 */
  uint64 u64DecGen;
  uint16 u16DecCfgW;
  uint16 u16DecCfgH;
  bool_t bChroma444;
  bool_t b444FallbackSent;
  bool_t bHasKeyframe;
  bool_t bDec444Fail;
  bool_t bBackWritten;
  af_vw_nvdec_api_st stNv;
  af_vw_avc_api_st stAvc;
  uint8 au8CfgAnnexb[AF_VW_CFG_ANNEXB_MAX];
  size_t uCfgAnnexbLen;
  bool_t bCfgSent;
  uint8 *pu8BackY;
  uint8 *pu8BackUV;
  uint16 u16BackW;
  uint16 u16BackH;
} af__lin_dec_state_st;

static af__lin_dec_state_st g_stDec;
static pthread_mutex_t g_stProbeMtx = PTHREAD_MUTEX_INITIALIZER;
static af__lin_probe_cache_st g_stProbeCache;

/* ---- HVCC -> Annex-B 与 NV12 打包辅助 ---- */

size_t af_vw_lin_gfx_hvcc_to_annexb(dm_in const uint8 *pu8In, dm_in size_t uInLen,
                                    dm_out uint8 *pu8Out, dm_in size_t uOutCap) {
  static const uint8 k_au8Sc[4] = {0x00u, 0x00u, 0x00u, 0x01u};
  size_t uOff = 0u, uWr = 0u;
  if ((NULL == pu8In) || (NULL == pu8Out) || (uInLen < 5u)) { return 0u; }
  while ((uOff + 4u) <= uInLen) {
    uint32 u32Nalu = ((uint32)pu8In[uOff] << 24) | ((uint32)pu8In[uOff + 1u] << 16) |
                     ((uint32)pu8In[uOff + 2u] << 8) | (uint32)pu8In[uOff + 3u];
    uOff += 4u;
    if ((0u == u32Nalu) || ((size_t)u32Nalu > (uInLen - uOff)) || ((uWr + 4u + (size_t)u32Nalu) > uOutCap)) { return 0u; }
    memcpy(pu8Out + uWr, k_au8Sc, 4u);
    memcpy(pu8Out + uWr + 4u, pu8In + uOff, (size_t)u32Nalu);
    uWr += 4u + (size_t)u32Nalu; uOff += (size_t)u32Nalu;
  }
  return (uOff == uInLen) ? uWr : 0u;
}

size_t af_vw_lin_gfx_uv_stride(dm_in uint16 u16W) { return (size_t)((u16W + 1u) / 2u) * 2u; }

bool_t af_vw_lin_gfx_pack_nv12(dm_in const af_vw_av_frame_hdr_st *pstF, dm_in uint16 u16W,
                               dm_in uint16 u16H, dm_out uint8 *pu8Y, dm_out uint8 *pu8Uv) {
  uint16 u16Y = 0u, u16X = 0u, u16ChH = (uint16)((u16H + 1u) / 2u), u16ChW = (uint16)((u16W + 1u) / 2u);
  size_t uUvStride = af_vw_lin_gfx_uv_stride(u16W);
  bool_t bIsNv12 = DM_FALSE;
  if ((NULL == pstF) || (0u == u16W) || (0u == u16H) || (NULL == pu8Y) || (NULL == pu8Uv) ||
      (NULL == pstF->apu8Data[0]) || (NULL == pstF->apu8Data[1]) || (pstF->aiLine[0] < (int)u16W)) { return DM_FALSE; }
  bIsNv12 = (NULL == pstF->apu8Data[2]) ? DM_TRUE : DM_FALSE;
  if (bIsNv12 && (pstF->aiLine[1] < (int)u16W)) { return DM_FALSE; }
  if ((!bIsNv12) && ((pstF->aiLine[1] < (int)u16ChW) || (pstF->aiLine[2] < (int)u16ChW))) { return DM_FALSE; }
  for (u16Y = 0u; u16Y < u16H; u16Y++) {
    memcpy(pu8Y + ((size_t)u16Y * u16W), pstF->apu8Data[0] + ((size_t)u16Y * (size_t)pstF->aiLine[0]), u16W);
  }
  if (bIsNv12) {
    size_t uCopyUv = ((size_t)pstF->aiLine[1] >= uUvStride) ? uUvStride : (size_t)u16W;
    for (u16Y = 0u; u16Y < u16ChH; u16Y++) {
      uint8 *pu8Dst = pu8Uv + ((size_t)u16Y * uUvStride);
      memcpy(pu8Dst, pstF->apu8Data[1] + ((size_t)u16Y * (size_t)pstF->aiLine[1]), uCopyUv);
      if (uCopyUv < uUvStride) { pu8Dst[uUvStride - 1u] = 128u; }
    }
    return DM_TRUE;
  }
  for (u16Y = 0u; u16Y < u16ChH; u16Y++) {
    const uint8 *pu8U = pstF->apu8Data[1] + ((size_t)u16Y * (size_t)pstF->aiLine[1]);
    const uint8 *pu8V = pstF->apu8Data[2] + ((size_t)u16Y * (size_t)pstF->aiLine[2]);
    uint8 *pu8Dst = pu8Uv + ((size_t)u16Y * uUvStride);
    for (u16X = 0u; u16X < u16ChW; u16X++) { pu8Dst[(size_t)u16X * 2u] = pu8U[u16X]; pu8Dst[((size_t)u16X * 2u) + 1u] = pu8V[u16X]; }
  }
  return DM_TRUE;
}

/* ---- 符号加载与 NV12 双平面解码管线（NVDEC 主路 + libavcodec 兜底） ---- */

static bool_t af__load_dl_table(dm_out void *pvBase, dm_io void *pvLib,
                                dm_in const af__sym_ent_st *pastTab, dm_in size_t uCnt) {
  size_t i = 0u;
  bool_t bAllOk = (NULL != pvLib) ? DM_TRUE : DM_FALSE;
  for (i = 0u; i < uCnt; i++) {
    void *pvS = (NULL != pvLib) ? dlsym(pvLib, pastTab[i].pcName) : NULL;
    memcpy((uint8 *)pvBase + pastTab[i].uOff, &pvS, sizeof(pvS));
    if (NULL == pvS) { bAllOk = DM_FALSE; }
  }
  return bAllOk;
}

static bool_t af__back_planes_ensure(dm_in uint16 u16W, dm_in uint16 u16H) {
  size_t uY = (size_t)u16W * (size_t)u16H;
  size_t uUv = af_vw_lin_gfx_uv_stride(u16W) * (size_t)((u16H + 1u) / 2u);
  if ((0u == u16W) || (0u == u16H)) { return DM_FALSE; }
  if ((g_stDec.u16BackW == u16W) && (g_stDec.u16BackH == u16H) && (NULL != g_stDec.pu8BackY) && (NULL != g_stDec.pu8BackUV)) { return DM_TRUE; }
  if (NULL != g_stDec.pu8BackY) { dm_free_tag(g_stDec.pu8BackY); g_stDec.pu8BackY = NULL; }
  if (NULL != g_stDec.pu8BackUV) { dm_free_tag(g_stDec.pu8BackUV); g_stDec.pu8BackUV = NULL; }
  g_stDec.pu8BackY = (uint8 *)dm_malloc_tag(uY, AF_TAG_VIEWER_GFX);
  g_stDec.pu8BackUV = (uint8 *)dm_malloc_tag(uUv, AF_TAG_VIEWER_GFX);
  if ((NULL == g_stDec.pu8BackY) || (NULL == g_stDec.pu8BackUV)) {
    if (NULL != g_stDec.pu8BackY) { dm_free_tag(g_stDec.pu8BackY); g_stDec.pu8BackY = NULL; }
    if (NULL != g_stDec.pu8BackUV) { dm_free_tag(g_stDec.pu8BackUV); g_stDec.pu8BackUV = NULL; }
    g_stDec.u16BackW = 0u; g_stDec.u16BackH = 0u; return DM_FALSE;
  }
  g_stDec.u16BackW = u16W; g_stDec.u16BackH = u16H;
  return DM_TRUE;
}

static bool_t af__nvdec_load(dm_io af_vw_nvdec_api_st *pstNv) {
  static const af__sym_ent_st k_astCu[] = {
      {offsetof(af_vw_nvdec_api_st, pfCuInit), "cuInit"}, {offsetof(af_vw_nvdec_api_st, pfCuDevGet), "cuDeviceGet"},
      {offsetof(af_vw_nvdec_api_st, pfCuCtxCreate), "cuCtxCreate_v2"}, {offsetof(af_vw_nvdec_api_st, pfCuCtxDestroy), "cuCtxDestroy_v2"},
      {offsetof(af_vw_nvdec_api_st, pfCuCtxPush), "cuCtxPushCurrent_v2"}, {offsetof(af_vw_nvdec_api_st, pfCuCtxPop), "cuCtxPopCurrent_v2"},
      {offsetof(af_vw_nvdec_api_st, pfCuMemcpy2D), "cuMemcpy2D_v2"}};
  static const af__sym_ent_st k_astCv[] = {
      {offsetof(af_vw_nvdec_api_st, pfGetCaps), "cuvidGetDecoderCaps"}, {offsetof(af_vw_nvdec_api_st, pfCreateParser), "cuvidCreateVideoParser"},
      {offsetof(af_vw_nvdec_api_st, pfDestroyParser), "cuvidDestroyVideoParser"}, {offsetof(af_vw_nvdec_api_st, pfParseData), "cuvidParseVideoData"},
      {offsetof(af_vw_nvdec_api_st, pfCreateDec), "cuvidCreateDecoder"}, {offsetof(af_vw_nvdec_api_st, pfDestroyDec), "cuvidDestroyDecoder"},
      {offsetof(af_vw_nvdec_api_st, pfDecPic), "cuvidDecodePicture"}, {offsetof(af_vw_nvdec_api_st, pfMapFrame64), "cuvidMapVideoFrame64"},
      {offsetof(af_vw_nvdec_api_st, pfUnmapFrame64), "cuvidUnmapVideoFrame64"}};
  int iDev = 0;
  af_vw_cuvid_caps_st stCaps;
  if (pstNv->bLoaded) { return (NULL != pstNv->pvCuCtx) ? DM_TRUE : DM_FALSE; }
  pstNv->bLoaded = DM_TRUE;
  pstNv->pvCudaLib = dlopen("libcuda.so.1", RTLD_LAZY | RTLD_LOCAL);
  pstNv->pvCuvidLib = dlopen("libnvcuvid.so.1", RTLD_LAZY | RTLD_LOCAL);
  if ((NULL == pstNv->pvCudaLib) || (NULL == pstNv->pvCuvidLib)) { return DM_FALSE; }
  if ((!af__load_dl_table(pstNv, pstNv->pvCudaLib, k_astCu, sizeof(k_astCu) / sizeof(k_astCu[0]))) ||
      (!af__load_dl_table(pstNv, pstNv->pvCuvidLib, k_astCv, sizeof(k_astCv) / sizeof(k_astCv[0])))) { return DM_FALSE; }
  if ((0 != pstNv->pfCuInit(0u)) || (0 != pstNv->pfCuDevGet(&iDev, 0)) ||
      (0 != pstNv->pfCuCtxCreate(&pstNv->pvCuCtx, 0u, iDev))) { pstNv->pvCuCtx = NULL; return DM_FALSE; }
  memset(&stCaps, 0, sizeof(stCaps)); stCaps.eCodecType = AF_VW_CUVID_CODEC_HEVC; stCaps.eChromaFormat = AF_VW_CUVID_CHROMA_420;
  if ((0 == pstNv->pfGetCaps(&stCaps)) && (0u != stCaps.bIsSupported)) { pstNv->b420 = DM_TRUE; }
  memset(&stCaps, 0, sizeof(stCaps)); stCaps.eCodecType = AF_VW_CUVID_CODEC_HEVC; stCaps.eChromaFormat = AF_VW_CUVID_CHROMA_444;
  if ((0 == pstNv->pfGetCaps(&stCaps)) && (0u != stCaps.bIsSupported)) { pstNv->b444 = DM_TRUE; }
  (void)pstNv->pfCuCtxPop(NULL);
  if (!pstNv->b420) { (void)pstNv->pfCuCtxDestroy(pstNv->pvCuCtx); pstNv->pvCuCtx = NULL; }
  return pstNv->b420;
}

static int af__nvdec_on_seq(void *pvUser, af_vw_cuvid_fmt_st *pstFmt) {
  af__lin_dec_state_st *pstD = (af__lin_dec_state_st *)pvUser;
  af_vw_cuvid_create_info_st stCi;
  unsigned int uW = 0u, uH = 0u, uSurfs = 0u;
  if ((NULL == pstD) || (NULL == pstFmt) || (NULL == pstD->stNv.pfCreateDec)) { return 0; }
  uW = (pstFmt->dispR > pstFmt->dispL) ? (unsigned int)(pstFmt->dispR - pstFmt->dispL) : pstFmt->codedW;
  uH = (pstFmt->dispB > pstFmt->dispT) ? (unsigned int)(pstFmt->dispB - pstFmt->dispT) : pstFmt->codedH;
  if ((0u == uW) || (0u == uH)) { return 0; }
  if ((AF_VW_CUVID_CHROMA_444 == pstFmt->chromaFormat) && (!pstD->stNv.b444)) { pstD->bDec444Fail = DM_TRUE; return 0; }
  if (NULL != pstD->stNv.pvDec) { (void)pstD->stNv.pfDestroyDec(pstD->stNv.pvDec); pstD->stNv.pvDec = NULL; }
  uSurfs = (pstFmt->minSurfs > 0u) ? ((unsigned int)pstFmt->minSurfs + 4u) : 8u;
  memset(&stCi, 0, sizeof(stCi));
  stCi.ulWidth = pstFmt->codedW; stCi.ulHeight = pstFmt->codedH; stCi.ulNumDecodeSurfaces = uSurfs;
  stCi.CodecType = pstFmt->codec; stCi.ChromaFormat = pstFmt->chromaFormat; stCi.bitDepthMinus8 = pstFmt->lumaDepthM8;
  stCi.ulMaxWidth = pstFmt->codedW; stCi.ulMaxHeight = pstFmt->codedH; stCi.OutputFormat = AF_VW_CUVID_FMT_NV12;
  stCi.ulTargetWidth = uW; stCi.ulTargetHeight = uH; stCi.ulNumOutputSurfaces = 2u;
  stCi.dispArea[0] = (short)pstFmt->dispL; stCi.dispArea[1] = (short)pstFmt->dispT;
  stCi.dispArea[2] = (short)pstFmt->dispR; stCi.dispArea[3] = (short)pstFmt->dispB;
  if (0 != pstD->stNv.pfCreateDec(&pstD->stNv.pvDec, &stCi)) {
    pstD->stNv.pvDec = NULL; if (AF_VW_CUVID_CHROMA_444 == pstFmt->chromaFormat) { pstD->bDec444Fail = DM_TRUE; } return 0;
  }
  pstD->stNv.u16DecW = (uint16)uW; pstD->stNv.u16DecH = (uint16)uH;
  pstD->u16DecCfgW = (uint16)uW; pstD->u16DecCfgH = (uint16)uH;
  return (int)uSurfs;
}

static int af__nvdec_on_dec(void *pvUser, void *pvPicParams) {
  af__lin_dec_state_st *pstD = (af__lin_dec_state_st *)pvUser;
  return ((NULL != pstD) && (NULL != pstD->stNv.pvDec) && (0 == pstD->stNv.pfDecPic(pstD->stNv.pvDec, pvPicParams))) ? 1 : 0;
}

static int af__nvdec_on_disp(void *pvUser, af_vw_cuvid_disp_info_st *pstDisp) {
  af__lin_dec_state_st *pstD = (af__lin_dec_state_st *)pvUser;
  af_vw_cuvid_proc_params_st stProc;
  af_cu_devptr_t uDevPtr = 0u;
  unsigned int uPitch = 0u;
  af_vw_cu_memcpy2d_st stCp;
  if ((NULL == pstD) || (NULL == pstDisp) || (NULL == pstD->stNv.pvDec)) { return 0; }
  if (!af__back_planes_ensure(pstD->stNv.u16DecW, pstD->stNv.u16DecH)) { return 1; }
  memset(&stProc, 0, sizeof(stProc)); stProc.progFrame = pstDisp->progFrame; stProc.tff = pstDisp->tff;
  if (0 != pstD->stNv.pfMapFrame64(pstD->stNv.pvDec, pstDisp->picIdx, &uDevPtr, &uPitch, &stProc)) { return 1; }
  memset(&stCp, 0, sizeof(stCp));
  stCp.srcMemoryType = 2; stCp.srcDevice = uDevPtr; stCp.srcPitch = (size_t)uPitch;
  stCp.dstMemoryType = 1; stCp.dstHost = pstD->pu8BackY; stCp.dstPitch = (size_t)pstD->u16BackW;
  stCp.WidthInBytes = (size_t)pstD->u16BackW; stCp.Height = (size_t)pstD->u16BackH;
  if (0 == pstD->stNv.pfCuMemcpy2D(&stCp)) {
    size_t uUvStride = af_vw_lin_gfx_uv_stride(pstD->u16BackW);
    stCp.srcY = (size_t)pstD->u16BackH; stCp.dstHost = pstD->pu8BackUV; stCp.dstPitch = uUvStride;
    stCp.WidthInBytes = ((size_t)uPitch < uUvStride) ? (size_t)uPitch : uUvStride;
    stCp.Height = (size_t)((pstD->u16BackH + 1u) / 2u);
    if (0 == pstD->stNv.pfCuMemcpy2D(&stCp)) { pstD->bBackWritten = DM_TRUE; }
  }
  (void)pstD->stNv.pfUnmapFrame64(pstD->stNv.pvDec, uDevPtr);
  return 1;
}

static bool_t af__avc_load(dm_io af_vw_avc_api_st *pstA) {
  static const char *const k_apcAvc[4] = {"libavcodec.so.62", "libavcodec.so.61", "libavcodec.so.60", "libavcodec.so.59"};
  static const char *const k_apcAvu[4] = {"libavutil.so.60", "libavutil.so.59", "libavutil.so.58", "libavutil.so.57"};
  static const af__sym_ent_st k_astC[] = {
      {offsetof(af_vw_avc_api_st, pfFindByName), "avcodec_find_decoder_by_name"}, {offsetof(af_vw_avc_api_st, pfAllocCtx), "avcodec_alloc_context3"},
      {offsetof(af_vw_avc_api_st, pfFreeCtx), "avcodec_free_context"}, {offsetof(af_vw_avc_api_st, pfOpen2), "avcodec_open2"},
      {offsetof(af_vw_avc_api_st, pfSendPkt), "avcodec_send_packet"}, {offsetof(af_vw_avc_api_st, pfRecvFrame), "avcodec_receive_frame"},
      {offsetof(af_vw_avc_api_st, pfPktAlloc), "av_packet_alloc"}, {offsetof(af_vw_avc_api_st, pfPktFree), "av_packet_free"},
      {offsetof(af_vw_avc_api_st, pfNewPkt), "av_new_packet"}, {offsetof(af_vw_avc_api_st, pfPktUnref), "av_packet_unref"}};
  static const af__sym_ent_st k_astU[] = {
      {offsetof(af_vw_avc_api_st, pfFrameAlloc), "av_frame_alloc"}, {offsetof(af_vw_avc_api_st, pfFrameFree), "av_frame_free"},
      {offsetof(af_vw_avc_api_st, pfFrameUnref), "av_frame_unref"}};
  size_t i = 0u;
  if (pstA->bLoaded) { return (NULL != pstA->pfFindByName) ? DM_TRUE : DM_FALSE; }
  pstA->bLoaded = DM_TRUE;
  for (i = 0u; (i < 4u) && (NULL == pstA->pvAvcLib); i++) { pstA->pvAvcLib = dlopen(k_apcAvc[i], RTLD_LAZY | RTLD_LOCAL); }
  for (i = 0u; (i < 4u) && (NULL == pstA->pvAvuLib); i++) { pstA->pvAvuLib = dlopen(k_apcAvu[i], RTLD_LAZY | RTLD_LOCAL); }
  if ((NULL == pstA->pvAvcLib) || (NULL == pstA->pvAvuLib)) { return DM_FALSE; }
  if ((!af__load_dl_table(pstA, pstA->pvAvcLib, k_astC, sizeof(k_astC) / sizeof(k_astC[0]))) ||
      (!af__load_dl_table(pstA, pstA->pvAvuLib, k_astU, sizeof(k_astU) / sizeof(k_astU[0]))) ||
      (NULL == pstA->pfFindByName("hevc"))) {
    pstA->pfFindByName = NULL;
    return DM_FALSE;
  }
  return DM_TRUE;
}

static void af__nvdec_unload(dm_io af_vw_nvdec_api_st *pstNv) {
  if (NULL != pstNv->pvCuCtx) { (void)pstNv->pfCuCtxDestroy(pstNv->pvCuCtx); pstNv->pvCuCtx = NULL; }
  if (NULL != pstNv->pvCuvidLib) { (void)dlclose(pstNv->pvCuvidLib); pstNv->pvCuvidLib = NULL; }
  if (NULL != pstNv->pvCudaLib) { (void)dlclose(pstNv->pvCudaLib); pstNv->pvCudaLib = NULL; }
}

static void af__avc_unload(dm_io af_vw_avc_api_st *pstA) {
  if (NULL != pstA->pvAvcLib) { (void)dlclose(pstA->pvAvcLib); pstA->pvAvcLib = NULL; }
  if (NULL != pstA->pvAvuLib) { (void)dlclose(pstA->pvAvuLib); pstA->pvAvuLib = NULL; }
}

static void af__dec_reset_on_worker(void) {
  if (NULL != g_stDec.stNv.pvCuCtx) { (void)g_stDec.stNv.pfCuCtxPush(g_stDec.stNv.pvCuCtx); }
  if (NULL != g_stDec.stNv.pvParser) { (void)g_stDec.stNv.pfDestroyParser(g_stDec.stNv.pvParser); g_stDec.stNv.pvParser = NULL; }
  if (NULL != g_stDec.stNv.pvDec) { (void)g_stDec.stNv.pfDestroyDec(g_stDec.stNv.pvDec); g_stDec.stNv.pvDec = NULL; }
  if (NULL != g_stDec.stNv.pvCuCtx) { (void)g_stDec.stNv.pfCuCtxPop(NULL); }
  if (NULL != g_stDec.stAvc.pvCtx) { g_stDec.stAvc.pfFreeCtx(&g_stDec.stAvc.pvCtx); }
  if (NULL != g_stDec.stAvc.pvPkt) { g_stDec.stAvc.pfPktFree(&g_stDec.stAvc.pvPkt); }
  if (NULL != g_stDec.stAvc.pvFrame) { g_stDec.stAvc.pfFrameFree(&g_stDec.stAvc.pvFrame); }
  g_stDec.uCfgAnnexbLen = 0u; g_stDec.bCfgSent = DM_FALSE;
  g_stDec.bHasKeyframe = DM_FALSE; g_stDec.bDec444Fail = DM_FALSE; g_stDec.bBackWritten = DM_FALSE;
}

static int af__dec_open_on_worker(dm_in uint16 u16W, dm_in uint16 u16H, dm_in bool_t b444) {
  af__dec_reset_on_worker();
  g_stDec.u16DecCfgW = u16W; g_stDec.u16DecCfgH = u16H;
  if (af__nvdec_load(&g_stDec.stNv)) {
    af_vw_cuvid_parser_params_st stPp;
    if (b444 && (!g_stDec.stNv.b444)) { return AF_ERR_CLI_CODEC_420; }
    memset(&stPp, 0, sizeof(stPp));
    stPp.CodecType = AF_VW_CUVID_CODEC_HEVC; stPp.ulMaxNumDecodeSurfaces = 8u;
    stPp.ulClockRate = 1000000u; stPp.uFlags = 1u; stPp.pUserData = &g_stDec;
    stPp.pfnSeq = af__nvdec_on_seq; stPp.pfnDec = af__nvdec_on_dec; stPp.pfnDisp = af__nvdec_on_disp;
    (void)g_stDec.stNv.pfCuCtxPush(g_stDec.stNv.pvCuCtx);
    if (0 != g_stDec.stNv.pfCreateParser(&g_stDec.stNv.pvParser, &stPp)) { g_stDec.stNv.pvParser = NULL; }
    (void)g_stDec.stNv.pfCuCtxPop(NULL);
    if (NULL != g_stDec.stNv.pvParser) { return DM_SUCCESS; }
  }
  if (af__avc_load(&g_stDec.stAvc)) {
    const void *pvCodec = g_stDec.stAvc.pfFindByName("hevc");
    if (b444) { return AF_ERR_CLI_CODEC_420; }
    g_stDec.stAvc.pvCtx = g_stDec.stAvc.pfAllocCtx(pvCodec);
    g_stDec.stAvc.pvPkt = g_stDec.stAvc.pfPktAlloc();
    g_stDec.stAvc.pvFrame = g_stDec.stAvc.pfFrameAlloc();
    if ((NULL != g_stDec.stAvc.pvCtx) && (NULL != g_stDec.stAvc.pvPkt) && (NULL != g_stDec.stAvc.pvFrame) &&
        (0 == g_stDec.stAvc.pfOpen2(g_stDec.stAvc.pvCtx, pvCodec, NULL))) { return DM_SUCCESS; }
    af__dec_reset_on_worker();
  }
  return b444 ? AF_ERR_CLI_CODEC_420 : DM_UNSUPPORTED;
}

static void af__avc_copy_frame_on_worker(dm_in const af_vw_av_frame_hdr_st *pstF) {
  if (!af__back_planes_ensure(g_stDec.u16DecCfgW, g_stDec.u16DecCfgH)) { return; }
  if (af_vw_lin_gfx_pack_nv12(pstF, g_stDec.u16DecCfgW, g_stDec.u16DecCfgH, g_stDec.pu8BackY, g_stDec.pu8BackUV)) {
    g_stDec.bBackWritten = DM_TRUE;
  }
}

static bool_t af__dec_feed_annexb_on_worker(dm_in const uint8 *pu8Data, dm_in size_t uLen, dm_in uint64 u64PtsUs) {
  if ((NULL == pu8Data) || (0u == uLen)) { return DM_FALSE; }
  g_stDec.bBackWritten = DM_FALSE;
  if ((NULL != g_stDec.stNv.pvParser) && (NULL != g_stDec.stNv.pvCuCtx)) {
    af_vw_cuvid_pkt_st stPkt = {AF_VW_CUVID_PKT_TS | AF_VW_CUVID_PKT_EOP, (unsigned long)uLen, pu8Data, (long long)u64PtsUs};
    (void)g_stDec.stNv.pfCuCtxPush(g_stDec.stNv.pvCuCtx);
    (void)g_stDec.stNv.pfParseData(g_stDec.stNv.pvParser, &stPkt);
    (void)g_stDec.stNv.pfCuCtxPop(NULL);
    return g_stDec.bBackWritten;
  }
  if (NULL != g_stDec.stAvc.pvCtx) {
    af_vw_av_pkt_hdr_st *pstPkt = (af_vw_av_pkt_hdr_st *)g_stDec.stAvc.pvPkt;
    if (0 == g_stDec.stAvc.pfNewPkt(pstPkt, (int)uLen)) {
      memcpy(pstPkt->pu8Data, pu8Data, uLen); pstPkt->i64Pts = (int64)u64PtsUs;
      if (0 == g_stDec.stAvc.pfSendPkt(g_stDec.stAvc.pvCtx, pstPkt)) {
        while (0 == g_stDec.stAvc.pfRecvFrame(g_stDec.stAvc.pvCtx, g_stDec.stAvc.pvFrame)) {
          af__avc_copy_frame_on_worker((const af_vw_av_frame_hdr_st *)g_stDec.stAvc.pvFrame);
          g_stDec.stAvc.pfFrameUnref(g_stDec.stAvc.pvFrame);
        }
      }
      g_stDec.stAvc.pfPktUnref(pstPkt);
    }
    return g_stDec.bBackWritten;
  }
  return DM_FALSE;
}

static size_t af__build_config_annexb(dm_in const af_dp_vid_config_t *pstCfg,
                                      dm_out uint8 *pu8Out, dm_in size_t uOutCap) {
  static const uint8 k_au8Sc[4] = {0x00u, 0x00u, 0x00u, 0x01u};
  const uint8 *apu8Ps[3] = {pstCfg->vps, pstCfg->sps, pstCfg->pps};
  uint16 au16Len[3] = {pstCfg->vps_len, pstCfg->sps_len, pstCfg->pps_len};
  size_t uWr = 0u, i = 0u;
  for (i = 0u; i < 3u; i++) {
    if ((NULL == apu8Ps[i]) || (0u == au16Len[i]) || ((uWr + 4u + (size_t)au16Len[i]) > uOutCap)) { continue; }
    memcpy(pu8Out + uWr, k_au8Sc, 4u);
    memcpy(pu8Out + uWr + 4u, apu8Ps[i], au16Len[i]);
    uWr += 4u + (size_t)au16Len[i];
  }
  return uWr;
}

static bool_t af__va_has_vld(dm_io VADisplay pvDpy, dm_in VAProfile eProf) {
  VAEntrypoint aeEps[16];
  int iNum = 0, i = 0;
  if (VA_STATUS_SUCCESS != vaQueryConfigEntrypoints(pvDpy, eProf, aeEps, &iNum)) { return DM_FALSE; }
  for (i = 0; i < iNum; i++) { if (VAEntrypointVLD == aeEps[i]) { return DM_TRUE; } }
  return DM_FALSE;
}

static bool_t af__va_probe_ro(dm_out bool_t *pb444) {
  uint32 u32Idx = 0u;
  *pb444 = DM_FALSE;
  for (u32Idx = AF_VW_VA_MIN; u32Idx <= AF_VW_VA_MAX; u32Idx++) {
    char acPath[32];
    int iFd = -1, iMaj = 0, iMin = 0;
    VADisplay pvDpy = NULL;
    (void)snprintf(acPath, sizeof(acPath), "/dev/dri/renderD%u", (unsigned)u32Idx);
    iFd = open(acPath, O_RDWR | O_CLOEXEC);
    if (iFd < 0) { continue; }
    pvDpy = vaGetDisplayDRM(iFd);
    if ((NULL != pvDpy) && (VA_STATUS_SUCCESS == vaInitialize(pvDpy, &iMaj, &iMin)) && af__va_has_vld(pvDpy, VAProfileHEVCMain)) {
#ifdef VAProfileHEVCMain444_10
      if (af__va_has_vld(pvDpy, VAProfileHEVCMain444_10)) { *pb444 = DM_TRUE; }
#endif
#ifdef VAProfileHEVCMain444
      if (af__va_has_vld(pvDpy, VAProfileHEVCMain444)) { *pb444 = DM_TRUE; }
#endif
      (void)vaTerminate(pvDpy); (void)close(iFd); return DM_TRUE;
    }
    if (NULL != pvDpy) { (void)vaTerminate(pvDpy); }
    (void)close(iFd);
  }
  return DM_FALSE;
}

/* ---- 独立解码工作线程与有界 FIFO 队列（零阻塞 af_cli_vid / 零与 GTK 渲染互锁） ---- */

static void af__dec_job_free(dm_io af__lin_dec_job_st *pstJob) {
  if (NULL == pstJob) { return; }
  if (NULL != pstJob->pu8Data) { dm_free_tag(pstJob->pu8Data); }
  dm_free_tag(pstJob);
}

static af__lin_dec_job_st *af__q_pop_locked(void) {
  af__lin_dec_job_st *pstJob = NULL;
  if (0u == g_stDec.u32QCnt) { return NULL; }
  pstJob = g_stDec.apstQ[g_stDec.u32QHead];
  g_stDec.apstQ[g_stDec.u32QHead] = NULL;
  g_stDec.u32QHead = (g_stDec.u32QHead + 1u) % AF_VW_DEC_Q_CAP;
  g_stDec.u32QCnt--;
  return pstJob;
}

static void af__q_clear_locked(dm_in bool_t bKeepCtrl, dm_in bool_t bKeepCfg) {
  af__lin_dec_job_st *apstKeep[AF_VW_DEC_Q_CAP];
  uint32 u32Keep = 0u, i = 0u;
  while (g_stDec.u32QCnt > 0u) {
    af__lin_dec_job_st *pstJ = af__q_pop_locked();
    bool_t bKeep = DM_FALSE;
    if (NULL == pstJ) { continue; }
    if (bKeepCtrl && (AF_DEC_OP_FRAME != pstJ->eOp)) { bKeep = DM_TRUE; }
    else if (bKeepCfg && (AF_DEC_OP_FRAME == pstJ->eOp) && (0u != (pstJ->u32Flags & AF_VFLAG_CONFIG))) { bKeep = DM_TRUE; }
    if (bKeep && (u32Keep < (AF_VW_DEC_Q_CAP - 1u))) {
      apstKeep[u32Keep++] = pstJ;
    } else {
      af__dec_job_free(pstJ);
    }
  }
  g_stDec.u32QHead = 0u;
  for (i = 0u; i < u32Keep; i++) { g_stDec.apstQ[i] = apstKeep[i]; }
  g_stDec.u32QCnt = u32Keep;
}

static bool_t af__q_push_locked(dm_io af__lin_dec_job_st *pstJob) {
  uint32 u32Tail = 0u;
  if (g_stDec.u32QCnt >= AF_VW_DEC_Q_CAP) { return DM_FALSE; }
  u32Tail = (g_stDec.u32QHead + g_stDec.u32QCnt) % AF_VW_DEC_Q_CAP;
  g_stDec.apstQ[u32Tail] = pstJob;
  g_stDec.u32QCnt++;
  return DM_TRUE;
}

static void af__publish_back_planes(void) {
  af_vw_lin_gfx_plane_swap(&g_stDec.pu8BackY, &g_stDec.pu8BackUV,
                           &g_stDec.u16BackW, &g_stDec.u16BackH);
  g_stDec.bBackWritten = DM_FALSE;
}

static void af__dec_handle_config_on_worker(dm_in const af__lin_dec_job_st *pstJob) {
  af_dp_vid_config_t stCfg;
  uint8 au8NewCfg[AF_VW_CFG_ANNEXB_MAX];
  size_t uNewLen = 0u;
  bool_t b444 = (0u != (pstJob->u32Flags & AF_VFLAG_CHROMA_444)) ? DM_TRUE : DM_FALSE;
  bool_t bDecAlive = ((NULL != g_stDec.stNv.pvParser) || (NULL != g_stDec.stAvc.pvCtx)) ? DM_TRUE : DM_FALSE;
  bool_t bSameCfg = DM_FALSE;
  if (AF_DP_OK != af_dp_vid_config_decode(&stCfg, pstJob->pu8Data, pstJob->u32Len)) { return; }
  uNewLen = af__build_config_annexb(&stCfg, au8NewCfg, sizeof(au8NewCfg));
  bSameCfg = (bDecAlive && (stCfg.width == g_stDec.u16DecCfgW) && (stCfg.height == g_stDec.u16DecCfgH) &&
              (b444 == g_stDec.bChroma444) && (uNewLen == g_stDec.uCfgAnnexbLen) &&
              ((0u == uNewLen) || (0 == memcmp(au8NewCfg, g_stDec.au8CfgAnnexb, uNewLen))))
                 ? DM_TRUE
                 : DM_FALSE;
  if (bSameCfg) { return; }
  g_stDec.bChroma444 = b444;
  {
    int iRc = af__dec_open_on_worker(stCfg.width, stCfg.height, b444);
    if (uNewLen > 0u) { memcpy(g_stDec.au8CfgAnnexb, au8NewCfg, uNewLen); }
    g_stDec.uCfgAnnexbLen = uNewLen;
    g_stDec.bCfgSent = DM_FALSE;
    g_stDec.bHasKeyframe = DM_FALSE;
    af_vw_lin_gfx_plane_set_size(stCfg.width, stCfg.height);
    if ((AF_ERR_CLI_CODEC_420 == iRc) && (!g_stDec.b444FallbackSent)) {
      g_stDec.b444FallbackSent = DM_TRUE;
      af_client_on_decoder_444_unsupported(pstJob->u64Gen);
    }
  }
}

static void af__dec_handle_frame_on_worker(dm_in const af__lin_dec_job_st *pstJob) {
  bool_t bKey = DM_FALSE, bPrepend = DM_FALSE;
  size_t uPrefix = 0u, uCap = 0u, uBody = 0u;
  uint8 *pu8Buf = NULL;
  if ((pstJob->u64Gen != g_stDec.u64DecGen) || (pstJob->u64Gen != atomic_load(&g_stDec.a64ActiveGen)) ||
      (NULL == pstJob->pu8Data) || (0u == pstJob->u32Len)) { return; }
  if (0u != (pstJob->u32Flags & AF_VFLAG_CONFIG)) {
    af__dec_handle_config_on_worker(pstJob);
    return;
  }
  bKey = (0u != (pstJob->u32Flags & AF_VFLAG_KEYFRAME)) ? DM_TRUE : DM_FALSE;
  if ((!g_stDec.bHasKeyframe) && (!bKey)) { return; }
  if (bKey) { g_stDec.bHasKeyframe = DM_TRUE; }
  bPrepend = ((!g_stDec.bCfgSent) || bKey) ? DM_TRUE : DM_FALSE;
  uPrefix = (bPrepend && (g_stDec.uCfgAnnexbLen > 0u)) ? g_stDec.uCfgAnnexbLen : 0u;
  uCap = uPrefix + (size_t)pstJob->u32Len + 64u;
  pu8Buf = (uint8 *)dm_malloc_tag(uCap, AF_TAG_VIEWER_GFX);
  if (NULL != pu8Buf) {
    if (uPrefix > 0u) { memcpy(pu8Buf, g_stDec.au8CfgAnnexb, uPrefix); g_stDec.bCfgSent = DM_TRUE; }
    uBody = af_vw_lin_gfx_hvcc_to_annexb(pstJob->pu8Data, pstJob->u32Len, pu8Buf + uPrefix, uCap - uPrefix);
    if ((uBody > 0u) && af__dec_feed_annexb_on_worker(pu8Buf, uPrefix + uBody, pstJob->u64CapUs)) {
      af__publish_back_planes();
    }
    dm_free_tag(pu8Buf);
  }
  if (g_stDec.bDec444Fail && (!g_stDec.b444FallbackSent)) {
    g_stDec.b444FallbackSent = DM_TRUE;
    af_client_on_decoder_444_unsupported(pstJob->u64Gen);
  }
}

static void *af__dec_worker_entry(void *pvArg) {
  (void)pvArg;
  for (;;) {
    af__lin_dec_job_st *pstJob = NULL;
    (void)pthread_mutex_lock(&g_stDec.stQMtx);
    while ((0u == g_stDec.u32QCnt) && (!g_stDec.bDecStop)) {
      (void)pthread_cond_wait(&g_stDec.stQCond, &g_stDec.stQMtx);
    }
    if (g_stDec.bDecStop) {
      (void)pthread_mutex_unlock(&g_stDec.stQMtx);
      break;
    }
    pstJob = af__q_pop_locked();
    (void)pthread_mutex_unlock(&g_stDec.stQMtx);
    if (NULL == pstJob) { continue; }
    if (AF_DEC_OP_OPEN == pstJob->eOp) {
      int iRc = DM_SUCCESS;
      if (pstJob->u64Gen != atomic_load(&g_stDec.a64ActiveGen)) {
        af__dec_job_free(pstJob);
        continue;
      }
      g_stDec.u64DecGen = pstJob->u64Gen;
      g_stDec.bChroma444 = pstJob->bChroma444;
      g_stDec.b444FallbackSent = DM_FALSE;
      af_vw_lin_gfx_plane_reset(pstJob->u16W, pstJob->u16H, DM_TRUE);
      iRc = af__dec_open_on_worker(pstJob->u16W, pstJob->u16H, pstJob->bChroma444);
      if ((AF_ERR_CLI_CODEC_420 == iRc) && pstJob->bChroma444) {
        g_stDec.b444FallbackSent = DM_TRUE;
        af_client_on_decoder_444_unsupported(pstJob->u64Gen);
      }
    } else if (AF_DEC_OP_RESET == pstJob->eOp) {
      if ((0u == pstJob->u64Gen) || (pstJob->u64Gen == g_stDec.u64DecGen)) {
        af__dec_reset_on_worker();
        g_stDec.u64DecGen = 0u;
        af_vw_lin_gfx_plane_reset(0u, 0u, DM_FALSE);
      }
    } else if (AF_DEC_OP_FRAME == pstJob->eOp) {
      af__dec_handle_frame_on_worker(pstJob);
    }
    af__dec_job_free(pstJob);
  }
  return NULL;
}

/* ---- 解码生命周期桥接、帧提交与编解码探测 ---- */

void af_vw_lin_gfx_dec_init(void) {
  memset(&g_stDec, 0, sizeof(g_stDec));
  atomic_init(&g_stDec.a64ActiveGen, 0ULL);
  if (0 == pthread_mutex_init(&g_stDec.stQMtx, NULL)) { g_stDec.bQMtxInit = DM_TRUE; }
  if (0 == pthread_cond_init(&g_stDec.stQCond, NULL)) { g_stDec.bQCondInit = DM_TRUE; }
  if (g_stDec.bQMtxInit && g_stDec.bQCondInit &&
      (0 == pthread_create(&g_stDec.stDecThr, NULL, af__dec_worker_entry, NULL))) {
    g_stDec.bDecThrRun = DM_TRUE;
  }
}

void af_vw_lin_gfx_dec_fini(void) {
  if (g_stDec.bQMtxInit) {
    (void)pthread_mutex_lock(&g_stDec.stQMtx);
    atomic_store(&g_stDec.a64ActiveGen, 0ULL);
    g_stDec.bDecStop = DM_TRUE;
    af__q_clear_locked(DM_FALSE, DM_FALSE);
    if (g_stDec.bQCondInit) { (void)pthread_cond_signal(&g_stDec.stQCond); }
    (void)pthread_mutex_unlock(&g_stDec.stQMtx);
  }
  if (g_stDec.bDecThrRun) {
    (void)pthread_join(g_stDec.stDecThr, NULL);
    g_stDec.bDecThrRun = DM_FALSE;
  }
  af__dec_reset_on_worker();
  if (NULL != g_stDec.pu8BackY) { dm_free_tag(g_stDec.pu8BackY); g_stDec.pu8BackY = NULL; }
  if (NULL != g_stDec.pu8BackUV) { dm_free_tag(g_stDec.pu8BackUV); g_stDec.pu8BackUV = NULL; }
  af__nvdec_unload(&g_stDec.stNv); af__avc_unload(&g_stDec.stAvc);
  if (g_stDec.bQCondInit) { (void)pthread_cond_destroy(&g_stDec.stQCond); g_stDec.bQCondInit = DM_FALSE; }
  if (g_stDec.bQMtxInit) { (void)pthread_mutex_destroy(&g_stDec.stQMtx); g_stDec.bQMtxInit = DM_FALSE; }
}

int af_vw_lin_gfx_dec_open(dm_in uint64 u64Gen, dm_in uint16 u16W, dm_in uint16 u16H,
                           dm_in bool_t bChroma444) {
  if (g_stDec.bQMtxInit && g_stDec.bDecThrRun) {
    af__lin_dec_job_st *pstJob = (af__lin_dec_job_st *)dm_calloc_tag(1u, sizeof(*pstJob), AF_TAG_VIEWER_GFX);
    if (NULL == pstJob) { return DM_ALLOC; }
    pstJob->eOp = AF_DEC_OP_OPEN; pstJob->u64Gen = u64Gen;
    pstJob->u16W = (u16W > 0u) ? u16W : 1920u; pstJob->u16H = (u16H > 0u) ? u16H : 1080u;
    pstJob->bChroma444 = bChroma444;
    (void)pthread_mutex_lock(&g_stDec.stQMtx);
    atomic_store(&g_stDec.a64ActiveGen, u64Gen);
    g_stDec.bQDropUntilKey = DM_FALSE;
    af__q_clear_locked(DM_FALSE, DM_FALSE);
    if (!af__q_push_locked(pstJob)) { af__dec_job_free(pstJob); }
    else { (void)pthread_cond_signal(&g_stDec.stQCond); }
    (void)pthread_mutex_unlock(&g_stDec.stQMtx);
  }
  return DM_SUCCESS;
}

void af_vw_lin_gfx_dec_close(dm_in uint64 u64Gen) {
  if (g_stDec.bQMtxInit && g_stDec.bDecThrRun) {
    bool_t bMatch = DM_FALSE;
    (void)pthread_mutex_lock(&g_stDec.stQMtx);
    if ((0u == u64Gen) || (u64Gen == atomic_load(&g_stDec.a64ActiveGen))) {
      atomic_store(&g_stDec.a64ActiveGen, 0ULL);
      g_stDec.bQDropUntilKey = DM_FALSE;
      af__q_clear_locked(DM_FALSE, DM_FALSE);
      bMatch = DM_TRUE;
    }
    if (bMatch) {
      af__lin_dec_job_st *pstJob = (af__lin_dec_job_st *)dm_calloc_tag(1u, sizeof(*pstJob), AF_TAG_VIEWER_GFX);
      if (NULL != pstJob) {
        pstJob->eOp = AF_DEC_OP_RESET; pstJob->u64Gen = u64Gen;
        if (!af__q_push_locked(pstJob)) { af__dec_job_free(pstJob); }
        else { (void)pthread_cond_signal(&g_stDec.stQCond); }
      }
    }
    (void)pthread_mutex_unlock(&g_stDec.stQMtx);
  }
}

bool_t af_vw_lin_gfx_dec_gen_valid(dm_in uint64 u64Gen) {
  return ((!g_stDec.bQMtxInit) || (u64Gen == atomic_load(&g_stDec.a64ActiveGen))) ? DM_TRUE : DM_FALSE;
}

int af_vw_lin_gfx_submit(dm_in const af_cli_vid_frame_st *pstFrame) {
  af__lin_dec_job_st *pstJob = NULL;
  bool_t bIsCfg = DM_FALSE, bCfgOrKey = DM_FALSE;
  if ((NULL == pstFrame) || (NULL == pstFrame->pu8Data) || (0u == pstFrame->u32Len) || (pstFrame->u32Len > AF_VW_DEC_BUF_MAX)) { return DM_INVALID; }
  if ((!g_stDec.bQMtxInit) || (!g_stDec.bDecThrRun)) { return DM_SUCCESS; }
  if (pstFrame->u64Gen != atomic_load(&g_stDec.a64ActiveGen)) { return DM_SUCCESS; }
  af_vw_lin_gfx_update_cursor_flags(pstFrame->u32Flags);
  bIsCfg = (0u != (pstFrame->u32Flags & AF_VFLAG_CONFIG)) ? DM_TRUE : DM_FALSE;
  bCfgOrKey = (bIsCfg || (0u != (pstFrame->u32Flags & AF_VFLAG_KEYFRAME))) ? DM_TRUE : DM_FALSE;
  pstJob = (af__lin_dec_job_st *)dm_calloc_tag(1u, sizeof(*pstJob), AF_TAG_VIEWER_GFX);
  if (NULL == pstJob) { return DM_SUCCESS; }
  pstJob->pu8Data = (uint8 *)dm_malloc_tag(pstFrame->u32Len, AF_TAG_VIEWER_GFX);
  if (NULL == pstJob->pu8Data) { dm_free_tag(pstJob); return DM_SUCCESS; }
  memcpy(pstJob->pu8Data, pstFrame->pu8Data, pstFrame->u32Len);
  pstJob->eOp = AF_DEC_OP_FRAME; pstJob->u64Gen = pstFrame->u64Gen;
  pstJob->u64CapUs = pstFrame->u64CaptureUs; pstJob->u32Flags = pstFrame->u32Flags;
  pstJob->u32Len = pstFrame->u32Len;
  (void)pthread_mutex_lock(&g_stDec.stQMtx);
  if (g_stDec.bDecStop || (pstFrame->u64Gen != atomic_load(&g_stDec.a64ActiveGen))) {
    af__dec_job_free(pstJob);
  } else if ((!bCfgOrKey) && g_stDec.bQDropUntilKey) {
    af__dec_job_free(pstJob);
  } else {
    if (bCfgOrKey) { g_stDec.bQDropUntilKey = DM_FALSE; }
    if (g_stDec.u32QCnt >= AF_VW_DEC_Q_CAP) {
      if (bCfgOrKey) {
        af__q_clear_locked(DM_TRUE, bIsCfg ? DM_FALSE : DM_TRUE);
      } else {
        g_stDec.bQDropUntilKey = DM_TRUE;
        af__dec_job_free(pstJob);
        pstJob = NULL;
      }
    }
    if (NULL != pstJob) {
      if (!af__q_push_locked(pstJob)) { af__dec_job_free(pstJob); }
      else { (void)pthread_cond_signal(&g_stDec.stQCond); }
    }
  }
  (void)pthread_mutex_unlock(&g_stDec.stQMtx);
  return DM_SUCCESS;
}

void af_vw_lin_gfx_probe(dm_out af_vw_codec_probe_st *pstOut) {
  if (NULL == pstOut) { return; }
  memset(pstOut, 0, sizeof(*pstOut)); (void)snprintf(pstOut->acDisplay, sizeof(pstOut->acDisplay), "egl_gtk4");
  pstOut->bWebViewReady = af_vw_lin_webview_ver(pstOut->acWebViewVer, sizeof(pstOut->acWebViewVer));
  (void)pthread_mutex_lock(&g_stProbeMtx);
  if (!g_stProbeCache.bValid) {
    bool_t bVa444 = DM_FALSE, bNvOk = DM_FALSE, bAvcOk = DM_FALSE;
    af_vw_nvdec_api_st stTNv; af_vw_avc_api_st stTAvc;
    memset(&stTNv, 0, sizeof(stTNv)); memset(&stTAvc, 0, sizeof(stTAvc));
    bNvOk = af__nvdec_load(&stTNv); af__nvdec_unload(&stTNv);
    if (!bNvOk) { bAvcOk = af__avc_load(&stTAvc); af__avc_unload(&stTAvc); }
    if (bNvOk) { (void)snprintf(g_stProbeCache.acBackend, sizeof(g_stProbeCache.acBackend), "nvdec"); g_stProbeCache.bHevc420 = DM_TRUE; g_stProbeCache.bHevc444 = DM_FALSE; }
    else if (af__va_probe_ro(&bVa444)) { (void)snprintf(g_stProbeCache.acBackend, sizeof(g_stProbeCache.acBackend), "vaapi"); g_stProbeCache.bHevc420 = DM_TRUE; g_stProbeCache.bHevc444 = DM_FALSE; }
    else if (bAvcOk) { (void)snprintf(g_stProbeCache.acBackend, sizeof(g_stProbeCache.acBackend), "libavcodec"); g_stProbeCache.bHevc420 = DM_TRUE; g_stProbeCache.bHevc444 = DM_FALSE; }
    else { (void)snprintf(g_stProbeCache.acBackend, sizeof(g_stProbeCache.acBackend), "none"); g_stProbeCache.bHevc444 = DM_FALSE; }
    g_stProbeCache.bValid = DM_TRUE;
  }
  (void)snprintf(pstOut->acBackend, sizeof(pstOut->acBackend), "%s", g_stProbeCache.acBackend);
  pstOut->bHevc420 = g_stProbeCache.bHevc420;
  pstOut->bHevc444 = g_stProbeCache.bHevc444;
  (void)pthread_mutex_unlock(&g_stProbeMtx);
}

void af_vw_plat_probe_codec(dm_out af_vw_codec_probe_st *pstOut) { af_vw_lin_gfx_probe(pstOut); }
